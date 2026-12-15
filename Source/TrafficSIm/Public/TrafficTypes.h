#pragma once
#include "CoreMinimal.h"
#include "ZoneGraphTypes.h"
#include "MassEntityTypes.h"
#include "Engine/DataTable.h"
#include "TrafficTypes.generated.h"

DECLARE_LOG_CATEGORY_EXTERN(LogTrafficLight, Log, All);


UENUM(BlueprintType)
enum class ETurnType:uint8
{
	Straight=0,
	RightTurn = 1,
	LeftTurn = 2,

};
UENUM(BlueprintType)
enum class ETrafficSignalType:uint8
{
	Straight= 0,
	StraightAndRight = 1,
	StraightYellow = 2,
	Left = 3,
	LeftYellow=4
};

/** 帧级扁平车道信号状态（仅供 Mass 只读快照查询使用） */
UENUM(BlueprintType)
enum class ELaneSignalState : uint8
{
	Uncontrolled = 0,
	Green        = 1,
	Yellow       = 2,
	Red          = 3
};

USTRUCT()
struct TRAFFICSIM_API FSide
{
	GENERATED_BODY()
	
	UPROPERTY()
	TArray<int32> Lanes; // Lanes on this side of the intersection
	
	UPROPERTY()
	TArray<uint8> EntryIndex; // IDs of lanes on this side of the intersection

	TArray<FVector> SlotPoitions; // Positions of slots for vehicles on this side

	TMap<int32, int32> LaneToSlotIndex; // Maps lane index to slot index

	TMultiMap<ETurnType, int32> TurnTypeToLanes; // Maps lane index to turn type

	bool bIsAloneSide = false; // If true, there is no opposite lane for this side
	FVector SideDirection; // Direction of the side

	int32 OppositeSideIndex = -1; // Index of the opposite side in the intersection

	UPROPERTY(EditAnywhere,Category="Period")
	TMap<ETrafficSignalType, float> Periods; // Periods for different traffic light phases

	void AddSlot(const FZoneGraphStorage* ZoneGraphStorage, int32 LaneIndex);


};

USTRUCT()
struct TRAFFICSIM_API FIntersectionData
{
	GENERATED_BODY()
	
	TArray<uint8> EntryIndex; // IDs of lanes at the intersection
	TArray<FSide> Sides;
	int32 AloneSide = -1; // Index of the alone side, -1 if none
	TMap<int32, bool> OpenLanes;

	//TODO::SideTypes
	void SideAddLane(const FZoneGraphStorage* ZoneGraphStorage, int32 LaneIndex);
	void SideSortLanes(const FZoneGraphStorage* ZoneGraphStorage);
	void FindAloneSide(const FZoneGraphStorage* ZoneGraphStorage);
	void SetSideOpenLanes(int32 SideIndex,ETurnType TurnType,bool Reset=false);
	void SetOpenLanes(TArray<int32> LaneIds);
	TArray<int32> GetAllLaneIndex();
	TArray<int32> GetOpenLaneIndex();
};

USTRUCT()
struct FTrafficLightInitData
{
	GENERATED_BODY()

	TArray<FTransform> TrafficLightTransforms;
	TMap<ETrafficSignalType, float> Periods;
	TArray<int32> ZoneIndex;
	TArray<int32> StartSideIndex;

	TArray<TMap<FName, TArray<int32>>> Arr_PhaseLanes;
	TArray<TMap<FName, FPhaseLanes>> Arr_PhaseControlledLanes;
	TArray<FName> Arr_CrossID;

};

USTRUCT()
struct FVehicleInitData
{
	GENERATED_BODY()
	TArray<FZoneGraphLaneLocation> LaneLocations;
	TArray<float> TargetSpeeds;
	TArray<float> MaxSpeeds;
	TArray<float> MinSpeeds;
	TArray<FZoneGraphTag> LaneSpeedTags;

};

USTRUCT(BlueprintType)
struct FZoneSegLane
{
	GENERATED_BODY()

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Road")
	TArray<int32> Lanes;
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Road")
	float StartDist;
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Road")
	float EndDist;
};

USTRUCT(BlueprintType)
struct FDTRoadLanes :public FTableRowBase
{
	GENERATED_BODY()
	//UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Road")
	//int64 RoadID;
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Road")
	TArray<FZoneSegLane> ZoneSegLanes;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Nav")
	int32 state=-1;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Nav")
	float speed;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Nav")
	float traveltime;

};

USTRUCT(BlueprintType)
struct FDTRoadGeoStatus : public FTableRowBase
{
	GENERATED_BODY();

	UPROPERTY(EditAnywhere, BlueprintReadWrite,Category="Nav")
	FString name;

	UPROPERTY(EditAnywhere,BlueprintReadWrite,Category="Nav")
	TArray<FVector> coords;

	UPROPERTY(EditAnywhere,BlueprintReadWrite,Category="Nav")
	int32 roadclass;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Nav")
	int32 state;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Nav")
	float speed;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Nav")
	float traveltime;

};

USTRUCT(BlueprintType)
struct FCrossPhaseLaneData :public FTableRowBase
{
	GENERATED_BODY()
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "CrossPhase")
	FName CrossID;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "CrossPhase")
	FName PhaseName;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "CrossPhase")
	int32 ZoneIndex;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "CrossPhase")
	TArray<int32> ControlledLaneIndice;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "CrossPhase")
	TArray<int32> LaneIndices;
	
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "CrossPhase")
	TArray<FName> CtrLaneSectIDs;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "CrossPhase")
	TArray<FName> TurnType;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "CrossPhase")
	TArray<FName> RoadNames;

};

USTRUCT()
struct FMassGlobalDespawnTag : public FMassTag
{
	GENERATED_BODY()
};

USTRUCT()
struct FVehicleDeleteTag : public FMassTag
{
	GENERATED_BODY()
};

USTRUCT(BlueprintType)
struct FTagLaneSpeed
{
	GENERATED_BODY()
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "TrafficSim")
	float MaxSpeed;
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "TrafficSim")
	float MinSpeed; // in meters

};

USTRUCT(BlueprintType)
struct FTagLaneGap
{
	GENERATED_BODY()
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "TrafficSim")
	float MaxGap;
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "TrafficSim")
	float MinGap; // in meters

};

USTRUCT(BlueprintType)
struct FPhaseLanes:public FTableRowBase
{
	GENERATED_BODY()


	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "TrafficSim")
	int32 ZoneIndex;
	FName CrossID;
	FName PhaseName;
	TArray<int32> PhaseLanes;
	TArray<FName> LaneSectIDs;
	TArray<FName> RoadIDs;
	TArray<int32> LaneGroups;
	TArray<FName> LaneTurnTypes;
	TArray<int32> ControlledLaneIndice;
};


USTRUCT(BlueprintType)
struct FRoadToLaneIndexRow :public FTableRowBase
{
	GENERATED_BODY()

	UPROPERTY(EditAnywhere,BlueprintReadWrite,Category="LaneID to Index")
	TArray<int32> LaneIndices;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "LaneID to Index")
	TArray<float> StartDist;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "LaneID to Index")
	TArray<float> EndDist;
 };

USTRUCT(BlueprintType)
struct FVehTypeRow :public FTableRowBase
{
	GENERATED_BODY()

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "LaneID to Index")
	FString TypeDescription;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "LaneID to Index")
	TArray<int32> TypeIndices;

};

USTRUCT(BlueprintType)
struct FOutterLaneVehicle
{
	GENERATED_BODY()

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "LaneVehicle")
	FName LaneSectID;
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "LaneVehicle")
	TArray<FName> VehicleIDs;
	UPROPERTY(EditAnywhere,BlueprintReadWrite,Category="LaneVehicle")
	float FlowSpeed;
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "LaneVehicle")
	TArray<int32> VehicleTypeIndices;
};

USTRUCT(BlueprintType)
struct FArrayInt
{
	GENERATED_BODY()
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "ArrayInt")
	TArray<int32> IntArray;

	FArrayInt() {}

	FArrayInt(const TArray<int32> InArray) :IntArray(InArray){ }
};


USTRUCT(BlueprintType)
struct FPhaseCtlInfo
{
	GENERATED_BODY()

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "PhaseControl")
	FName LaneSectID;
	UPROPERTY(EditAnywhere,BlueprintReadWrite,Category="PhaseLaneControl")
	FName TurnType;
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "PhaseControl")
	FName RoadID;
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "PhaseControl")
	int32 LaneGroup;
};

USTRUCT(BlueprintType)
struct FCtlLaneInfor
{
	GENERATED_BODY()

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "CtlLaneInfor")
	FTransform LaneTransform;
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "CtlLaneInfor")
	FName LaneSectID;
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "CtlLaneInfor")
	FName RoadID;
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "CtlLaneInfor")
	int32 LaneGroup;
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "CtlLaneInfor")
	TMap<FName, FName> PhaseTurnType;
};

USTRUCT(BlueprintType)
struct FRangedFloat
{
	GENERATED_BODY()
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RangedFloat")
	float MinValue;
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RangedFloat")
	float MaxValue;
	FRangedFloat() :MinValue(0.f), MaxValue(0.f) {}
	FRangedFloat(float InMin, float InMax) :MinValue(InMin), MaxValue(InMax) {}
};
USTRUCT(BlueprintType)
struct FTagLaneFillGap
{
	GENERATED_BODY()
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "TagedFillGaps")
	TMap<FZoneGraphTag, FRangedFloat> TagedGaps;
};

namespace TrafficSignalUtils
{
	/** 显式语义映射：严禁对 ETurnType 与 FZoneLaneSlotType 做序数强转（两者左右数值相反） */
	inline int32 TurnTypeToTurnFlags(const ETurnType TurnType)
	{
		switch (TurnType)
		{
		case ETurnType::Straight:
			return static_cast<int32>(EZoneLaneTurnFlags::Straight);
		case ETurnType::LeftTurn:
			return static_cast<int32>(EZoneLaneTurnFlags::LeftTurn);
		case ETurnType::RightTurn:
			return static_cast<int32>(EZoneLaneTurnFlags::RightTurn);
		default:
			return 0;
		}
	}

	inline int32 SlotTypeToTurnFlags(const FZoneLaneSlotType SlotType)
	{
		switch (SlotType)
		{
		case FZoneLaneSlotType::Straight:
			return static_cast<int32>(EZoneLaneTurnFlags::Straight);
		case FZoneLaneSlotType::LeftTurn:
			return static_cast<int32>(EZoneLaneTurnFlags::LeftTurn);
		case FZoneLaneSlotType::RightTurn:
			return static_cast<int32>(EZoneLaneTurnFlags::RightTurn);
		case FZoneLaneSlotType::StraightRight:
			return static_cast<int32>(EZoneLaneTurnFlags::Straight | EZoneLaneTurnFlags::RightTurn);
		case FZoneLaneSlotType::StraightLeft:
			return static_cast<int32>(EZoneLaneTurnFlags::Straight | EZoneLaneTurnFlags::LeftTurn);
		case FZoneLaneSlotType::LeftRight:
			return static_cast<int32>(EZoneLaneTurnFlags::LeftTurn | EZoneLaneTurnFlags::RightTurn);
		case FZoneLaneSlotType::StrLeftRight:
			return static_cast<int32>(EZoneLaneTurnFlags::Straight | EZoneLaneTurnFlags::LeftTurn | EZoneLaneTurnFlags::RightTurn);
		case FZoneLaneSlotType::TurnAround:
			return static_cast<int32>(EZoneLaneTurnFlags::TurnAround);
		case FZoneLaneSlotType::LeftTurnAround:
			return static_cast<int32>(EZoneLaneTurnFlags::LeftTurn | EZoneLaneTurnFlags::TurnAround);
		case FZoneLaneSlotType::StrLeftRightRound:
			return static_cast<int32>(EZoneLaneTurnFlags::Straight | EZoneLaneTurnFlags::LeftTurn | EZoneLaneTurnFlags::RightTurn | EZoneLaneTurnFlags::TurnAround);
		default:
			return 0;
		}
	}

	inline FString GetSingleTurnFlagDisplayName(const int32 TurnFlag)
	{
		if ((TurnFlag & static_cast<int32>(EZoneLaneTurnFlags::Straight)) != 0)
		{
			return TEXT("直行");
		}
		if ((TurnFlag & static_cast<int32>(EZoneLaneTurnFlags::LeftTurn)) != 0)
		{
			return TEXT("左转");
		}
		if ((TurnFlag & static_cast<int32>(EZoneLaneTurnFlags::RightTurn)) != 0)
		{
			return TEXT("右转");
		}
		if ((TurnFlag & static_cast<int32>(EZoneLaneTurnFlags::TurnAround)) != 0)
		{
			return TEXT("掉头");
		}
		return TEXT("禁行");
	}

	inline FString FormatTurnMaskSummary(const int32 TurnMask)
	{
		if (TurnMask == 0)
		{
			return TEXT("全红");
		}
		const int32 AllMask = static_cast<int32>(
			EZoneLaneTurnFlags::Straight | EZoneLaneTurnFlags::LeftTurn | EZoneLaneTurnFlags::RightTurn | EZoneLaneTurnFlags::TurnAround);
		if ((TurnMask & AllMask) == AllMask)
		{
			return TEXT("全向");
		}

		TArray<FString> Parts;
		if ((TurnMask & static_cast<int32>(EZoneLaneTurnFlags::Straight)) != 0)
		{
			Parts.Add(TEXT("直"));
		}
		if ((TurnMask & static_cast<int32>(EZoneLaneTurnFlags::LeftTurn)) != 0)
		{
			Parts.Add(TEXT("左"));
		}
		if ((TurnMask & static_cast<int32>(EZoneLaneTurnFlags::RightTurn)) != 0)
		{
			Parts.Add(TEXT("右"));
		}
		if ((TurnMask & static_cast<int32>(EZoneLaneTurnFlags::TurnAround)) != 0)
		{
			Parts.Add(TEXT("掉"));
		}
		return FString::Join(Parts, TEXT(""));
	}
}

/** 信号配时预设方案模板（用于一键打底，之后仍可在各相位自由微调） */
UENUM(BlueprintType)
enum class ESignalPlanTemplate : uint8
{
	Custom UMETA(DisplayName = "自定义相位"),
	SymmetricTwoPhase UMETA(DisplayName = "对称两相位"),
	SymmetricThreePhase_GroupA UMETA(DisplayName = "三相位·组A独立左转"),
	SymmetricThreePhase_GroupB UMETA(DisplayName = "三相位·组B独立左转"),
	SymmetricFourPhase UMETA(DisplayName = "对称四相位"),
	SingleSideRoundRobin UMETA(DisplayName = "单边轮放")
};

/** 单条相位放行流向规则：以路口边下标 + 转向掩码描述，不直接固化底层 LaneIndex，可跨路网重建稳定迁移 */
USTRUCT(BlueprintType)
struct TRAFFICSIM_API FSignalPhaseMovementRule
{
	GENERATED_BODY()

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "TrafficLight|Phase", meta = (DisplayName = "路口边下标"))
	int32 SideIndex = 0;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "TrafficLight|Phase", meta = (DisplayName = "放行转向掩码", Bitmask, BitmaskEnum = "/Script/ZoneGraph.EZoneLaneTurnFlags"))
	int32 AllowedTurnMask = 0;
};

/** 单个信号相位配置 */
USTRUCT(BlueprintType)
struct TRAFFICSIM_API FSignalPhaseConfig
{
	GENERATED_BODY()

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "TrafficLight|Phase", meta = (DisplayName = "相位标识"))
	FName PhaseId = NAME_None;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "TrafficLight|Phase", meta = (DisplayName = "相位显示名称"))
	FText DisplayName;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "TrafficLight|Phase", meta = (DisplayName = "相位说明"))
	FText Description;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "TrafficLight|Phase", meta = (DisplayName = "允许开关独立相位"))
	bool bCanToggle = false;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "TrafficLight|Phase", meta = (DisplayName = "是否启用"))
	bool bEnabled = true;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "TrafficLight|Phase", meta = (DisplayName = "绿灯时长(秒)", ClampMin = "4.0", ClampMax = "90.0"))
	float GreenDuration = 20.0f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "TrafficLight|Phase", meta = (DisplayName = "清空期损耗(秒)", ClampMin = "0.0", ClampMax = "10.0"))
	float ClearanceDuration = 3.0f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "TrafficLight|Phase", meta = (DisplayName = "放行流向规则"))
	TArray<FSignalPhaseMovementRule> Movements;

	int32 GetSideAllowedTurnMask(const int32 SideIndex) const
	{
		for (const FSignalPhaseMovementRule& Rule : Movements)
		{
			if (Rule.SideIndex == SideIndex)
			{
				return Rule.AllowedTurnMask;
			}
		}
		return 0;
	}

	void SetSideAllowedTurnMask(const int32 SideIndex, const int32 NewTurnMask)
	{
		if (NewTurnMask == 0)
		{
			Movements.RemoveAll([SideIndex](const FSignalPhaseMovementRule& Rule)
			{
				return Rule.SideIndex == SideIndex;
			});
			return;
		}

		for (FSignalPhaseMovementRule& Rule : Movements)
		{
			if (Rule.SideIndex == SideIndex)
			{
				Rule.AllowedTurnMask = NewTurnMask;
				return;
			}
		}

		FSignalPhaseMovementRule NewRule;
		NewRule.SideIndex = SideIndex;
		NewRule.AllowedTurnMask = NewTurnMask;
		Movements.Add(NewRule);
		Movements.Sort([](const FSignalPhaseMovementRule& A, const FSignalPhaseMovementRule& B)
		{
			return A.SideIndex < B.SideIndex;
		});
	}
};

/** 单路口信号灯相位方案（支持模板打底与自由流向编辑，含绿波相位差） */
USTRUCT(BlueprintType)
struct TRAFFICSIM_API FIntersectionSignalPlan
{
	GENERATED_BODY()

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "TrafficLight|Phase", meta = (DisplayName = "路口Zone下标"))
	int32 ZoneIndex = INDEX_NONE;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "TrafficLight|Phase", meta = (DisplayName = "相位方案模板"))
	ESignalPlanTemplate Template = ESignalPlanTemplate::SymmetricThreePhase_GroupA;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "TrafficLight|Phase", meta = (DisplayName = "绿波相位差(秒)", ClampMin = "-60.0", ClampMax = "60.0"))
	float CycleOffset = 0.0f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "TrafficLight|Phase", meta = (DisplayName = "相位序列"))
	TArray<FSignalPhaseConfig> Phases;

	float GetTotalCycleDuration() const
	{
		float Total = 0.0f;
		for (const FSignalPhaseConfig& Phase : Phases)
		{
			if (Phase.bEnabled)
			{
				Total += FMath::Max(0.0f, Phase.GreenDuration) + FMath::Max(0.0f, Phase.ClearanceDuration);
			}
		}
		return Total;
	}

	float GetEffectiveGreenDuration() const
	{
		float Total = 0.0f;
		for (const FSignalPhaseConfig& Phase : Phases)
		{
			if (Phase.bEnabled)
			{
				Total += FMath::Max(0.0f, Phase.GreenDuration);
			}
		}
		return Total;
	}

	float GetTotalClearanceDuration() const
	{
		float Total = 0.0f;
		for (const FSignalPhaseConfig& Phase : Phases)
		{
			if (Phase.bEnabled)
			{
				Total += FMath::Max(0.0f, Phase.ClearanceDuration);
			}
		}
		return Total;
	}

	int32 GetEnabledPhaseCount() const
	{
		int32 Count = 0;
		for (const FSignalPhaseConfig& Phase : Phases)
		{
			if (Phase.bEnabled)
			{
				++Count;
			}
		}
		return Count;
	}

	bool operator==(const FIntersectionSignalPlan& Other) const
	{
		if (ZoneIndex != Other.ZoneIndex
			|| Template != Other.Template
			|| !FMath::IsNearlyEqual(CycleOffset, Other.CycleOffset, 1e-3f)
			|| Phases.Num() != Other.Phases.Num())
		{
			return false;
		}
		for (int32 Index = 0; Index < Phases.Num(); ++Index)
		{
			const FSignalPhaseConfig& A = Phases[Index];
			const FSignalPhaseConfig& B = Other.Phases[Index];
			if (A.PhaseId != B.PhaseId
				|| A.bCanToggle != B.bCanToggle
				|| A.bEnabled != B.bEnabled
				|| !FMath::IsNearlyEqual(A.GreenDuration, B.GreenDuration, 1e-3f)
				|| !FMath::IsNearlyEqual(A.ClearanceDuration, B.ClearanceDuration, 1e-3f)
				|| A.Movements.Num() != B.Movements.Num())
			{
				return false;
			}
			for (int32 RuleIndex = 0; RuleIndex < A.Movements.Num(); ++RuleIndex)
			{
				if (A.Movements[RuleIndex].SideIndex != B.Movements[RuleIndex].SideIndex
					|| A.Movements[RuleIndex].AllowedTurnMask != B.Movements[RuleIndex].AllowedTurnMask)
				{
					return false;
				}
			}
		}
		return true;
	}

	bool operator!=(const FIntersectionSignalPlan& Other) const
	{
		return !(*this == Other);
	}
};

/** 某路口边当前实际配置并连通的有效转向摘要 */
USTRUCT(BlueprintType)
struct TRAFFICSIM_API FSignalEdgeAvailableTurns
{
	GENERATED_BODY()

	UPROPERTY(BlueprintReadOnly, Category = "TrafficLight|Diagnostics", meta = (DisplayName = "路口边下标"))
	int32 SideIndex = INDEX_NONE;

	UPROPERTY(BlueprintReadOnly, Category = "TrafficLight|Diagnostics", meta = (DisplayName = "实际连通转向掩码"))
	int32 AvailableTurnMask = 0;

	UPROPERTY(BlueprintReadOnly, Category = "TrafficLight|Diagnostics", meta = (DisplayName = "进口道数量"))
	int32 IncomingSlotCount = 0;

	UPROPERTY(BlueprintReadOnly, Category = "TrafficLight|Diagnostics", meta = (DisplayName = "转向路径数量"))
	int32 TotalLaneCount = 0;
};

/** 相位内几何冲突描述（软警告，允许应用） */
USTRUCT(BlueprintType)
struct TRAFFICSIM_API FSignalPhaseConflictInfo
{
	GENERATED_BODY()

	UPROPERTY(BlueprintReadOnly, Category = "TrafficLight|Diagnostics", meta = (DisplayName = "相位下标"))
	int32 PhaseIndex = INDEX_NONE;

	UPROPERTY(BlueprintReadOnly, Category = "TrafficLight|Diagnostics", meta = (DisplayName = "冲突边A"))
	int32 SideA = INDEX_NONE;

	UPROPERTY(BlueprintReadOnly, Category = "TrafficLight|Diagnostics", meta = (DisplayName = "冲突转向A"))
	int32 TurnFlagA = 0;

	UPROPERTY(BlueprintReadOnly, Category = "TrafficLight|Diagnostics", meta = (DisplayName = "冲突边B"))
	int32 SideB = INDEX_NONE;

	UPROPERTY(BlueprintReadOnly, Category = "TrafficLight|Diagnostics", meta = (DisplayName = "冲突转向B"))
	int32 TurnFlagB = 0;

	UPROPERTY(BlueprintReadOnly, Category = "TrafficLight|Diagnostics", meta = (DisplayName = "冲突路径A"))
	int32 LaneIndexA = INDEX_NONE;

	UPROPERTY(BlueprintReadOnly, Category = "TrafficLight|Diagnostics", meta = (DisplayName = "冲突路径B"))
	int32 LaneIndexB = INDEX_NONE;

	UPROPERTY(BlueprintReadOnly, Category = "TrafficLight|Diagnostics", meta = (DisplayName = "世界交点位置"))
	FVector WorldIntersectionPoint = FVector::ZeroVector;
};

/** 混行进口道部分放行阻塞提醒 */
USTRUCT(BlueprintType)
struct TRAFFICSIM_API FSignalSharedLaneWarning
{
	GENERATED_BODY()

	UPROPERTY(BlueprintReadOnly, Category = "TrafficLight|Diagnostics", meta = (DisplayName = "相位下标"))
	int32 PhaseIndex = INDEX_NONE;

	UPROPERTY(BlueprintReadOnly, Category = "TrafficLight|Diagnostics", meta = (DisplayName = "路口边下标"))
	int32 SideIndex = INDEX_NONE;

	UPROPERTY(BlueprintReadOnly, Category = "TrafficLight|Diagnostics", meta = (DisplayName = "进口道槽位下标"))
	int32 SourceSlotIndex = INDEX_NONE;

	UPROPERTY(BlueprintReadOnly, Category = "TrafficLight|Diagnostics", meta = (DisplayName = "槽位全转向掩码"))
	int32 SlotAvailableMask = 0;

	UPROPERTY(BlueprintReadOnly, Category = "TrafficLight|Diagnostics", meta = (DisplayName = "相位放行掩码"))
	int32 PhaseAllowedMask = 0;
};

/** 全周期未放行的有效转向提醒 */
USTRUCT(BlueprintType)
struct TRAFFICSIM_API FSignalUncoveredTurnWarning
{
	GENERATED_BODY()

	UPROPERTY(BlueprintReadOnly, Category = "TrafficLight|Diagnostics", meta = (DisplayName = "路口边下标"))
	int32 SideIndex = INDEX_NONE;

	UPROPERTY(BlueprintReadOnly, Category = "TrafficLight|Diagnostics", meta = (DisplayName = "未放行转向掩码"))
	int32 UncoveredTurnMask = 0;
};

/** 信号相位方案综合诊断结果 */
USTRUCT(BlueprintType)
struct TRAFFICSIM_API FSignalPlanDiagnostics
{
	GENERATED_BODY()

	UPROPERTY(BlueprintReadOnly, Category = "TrafficLight|Diagnostics", meta = (DisplayName = "各边有效转向"))
	TArray<FSignalEdgeAvailableTurns> AvailableEdges;

	UPROPERTY(BlueprintReadOnly, Category = "TrafficLight|Diagnostics", meta = (DisplayName = "几何冲突列表"))
	TArray<FSignalPhaseConflictInfo> Conflicts;

	UPROPERTY(BlueprintReadOnly, Category = "TrafficLight|Diagnostics", meta = (DisplayName = "混行阻塞提醒列表"))
	TArray<FSignalSharedLaneWarning> SharedLaneWarnings;

	UPROPERTY(BlueprintReadOnly, Category = "TrafficLight|Diagnostics", meta = (DisplayName = "全周期漏放提醒列表"))
	TArray<FSignalUncoveredTurnWarning> UncoveredTurns;

	UPROPERTY(BlueprintReadOnly, Category = "TrafficLight|Diagnostics", meta = (DisplayName = "汇总提示文本"))
	TArray<FText> WarningMessages;

	bool HasConflicts() const { return !Conflicts.IsEmpty(); }

	bool HasPhaseConflict(const int32 PhaseIndex) const
	{
		for (const FSignalPhaseConflictInfo& Info : Conflicts)
		{
			if (Info.PhaseIndex == PhaseIndex)
			{
				return true;
			}
		}
		return false;
	}

	bool IsEdgeTurnInConflict(const int32 PhaseIndex, const int32 SideIndex, const int32 TurnFlag) const
	{
		for (const FSignalPhaseConflictInfo& Info : Conflicts)
		{
			if (Info.PhaseIndex != PhaseIndex)
			{
				continue;
			}
			if ((Info.SideA == SideIndex && (Info.TurnFlagA & TurnFlag) != 0)
				|| (Info.SideB == SideIndex && (Info.TurnFlagB & TurnFlag) != 0))
			{
				return true;
			}
		}
		return false;
	}

	void CollectPhaseConflictPoints(const int32 PhaseIndex, TArray<FVector>& OutPoints) const
	{
		OutPoints.Reset();
		for (const FSignalPhaseConflictInfo& Info : Conflicts)
		{
			if (Info.PhaseIndex != PhaseIndex)
			{
				continue;
			}
			bool bDuplicate = false;
			for (const FVector& Existing : OutPoints)
			{
				if (FVector::DistSquared2D(Existing, Info.WorldIntersectionPoint) < FMath::Square(45.0))
				{
					bDuplicate = true;
					break;
				}
			}
			if (!bDuplicate)
			{
				OutPoints.Add(Info.WorldIntersectionPoint);
			}
		}
	}

	void CollectPhaseConflictLanes(const int32 PhaseIndex, TArray<int32>& OutLaneIndices) const
	{
		OutLaneIndices.Reset();
		for (const FSignalPhaseConflictInfo& Info : Conflicts)
		{
			if (Info.PhaseIndex != PhaseIndex)
			{
				continue;
			}
			if (Info.LaneIndexA != INDEX_NONE)
			{
				OutLaneIndices.AddUnique(Info.LaneIndexA);
			}
			if (Info.LaneIndexB != INDEX_NONE)
			{
				OutLaneIndices.AddUnique(Info.LaneIndexB);
			}
		}
	}
};

/** 编辑态 3D 信号灯面片临时预览覆盖 */
USTRUCT()
struct TRAFFICSIM_API FSignalPreviewLampOverride
{
	GENERATED_BODY()

	bool bActive = false;
	bool bInClearance = false;
	TMap<int32, int32> OpenTurnMaskBySide;
};

/** 绑定到具体 ZoneGraphStorage 的相位放行路径缓存 */
USTRUCT(BlueprintType)
struct TRAFFICSIM_API FResolvedSignalPhase
{
	GENERATED_BODY()

	UPROPERTY(BlueprintReadOnly, Category = "TrafficLight|Phase")
	FName PhaseId = NAME_None;

	UPROPERTY(BlueprintReadOnly, Category = "TrafficLight|Phase")
	int32 SourcePhaseIndex = INDEX_NONE;

	UPROPERTY(BlueprintReadOnly, Category = "TrafficLight|Phase")
	float GreenDuration = 0.0f;

	UPROPERTY(BlueprintReadOnly, Category = "TrafficLight|Phase")
	float ClearanceDuration = 0.0f;

	UPROPERTY(BlueprintReadOnly, Category = "TrafficLight|Phase")
	TArray<int32> OpenLaneIndices;
};

/** 路口当前逻辑时刻的信号灯运行快照 */
USTRUCT(BlueprintType)
struct TRAFFICSIM_API FIntersectionSignalRuntimeState
{
	GENERATED_BODY()

	UPROPERTY(BlueprintReadOnly, Category = "TrafficLight|Runtime")
	int32 ZoneIndex = INDEX_NONE;

	UPROPERTY(BlueprintReadOnly, Category = "TrafficLight|Runtime")
	int32 ActivePhaseIndex = INDEX_NONE;

	UPROPERTY(BlueprintReadOnly, Category = "TrafficLight|Runtime")
	FName ActivePhaseId = NAME_None;

	UPROPERTY(BlueprintReadOnly, Category = "TrafficLight|Runtime")
	bool bInClearance = false;

	UPROPERTY(BlueprintReadOnly, Category = "TrafficLight|Runtime")
	float RemainingSeconds = 0.0f;

	UPROPERTY(BlueprintReadOnly, Category = "TrafficLight|Runtime")
	float TotalCycleSeconds = 0.0f;

	UPROPERTY(BlueprintReadOnly, Category = "TrafficLight|Runtime")
	bool bValid = false;
};

/** 单个路口边当前的综合放行流向与倒计时快照（供 3D 倒计时屏与俯视角 HUD 共用） */
USTRUCT(BlueprintType)
struct TRAFFICSIM_API FEdgeSignalCountdownSnapshot
{
	GENERATED_BODY()

	UPROPERTY(BlueprintReadOnly, Category = "TrafficLight|Runtime")
	ELaneSignalState PrimaryState = ELaneSignalState::Uncontrolled;

	UPROPERTY(BlueprintReadOnly, Category = "TrafficLight|Runtime")
	int32 PrimaryRemainingSeconds = -1;

	UPROPERTY(BlueprintReadOnly, Category = "TrafficLight|Runtime")
	int32 OpenTurnMask = 0;

	UPROPERTY(BlueprintReadOnly, Category = "TrafficLight|Runtime")
	int32 ActivePhaseIndex = INDEX_NONE;

	UPROPERTY(BlueprintReadOnly, Category = "TrafficLight|Runtime")
	FName ActivePhaseId = NAME_None;

	UPROPERTY(BlueprintReadOnly, Category = "TrafficLight|Runtime")
	bool bInClearance = false;

	UPROPERTY(BlueprintReadOnly, Category = "TrafficLight|Runtime")
	bool bIsPreview = false;

	UPROPERTY(BlueprintReadOnly, Category = "TrafficLight|Runtime")
	bool bValid = false;
};
