#pragma once

#include "CoreMinimal.h"
#include "ZoneGraphTypes.h"
#include "TrafficTypes.h"
#include "RoadProceduralGenTypes.generated.h"

DECLARE_LOG_CATEGORY_EXTERN(LogRoadProceduralGen, Log, All);

UENUM(BlueprintType)
enum class ERoadProceduralVisualMode : uint8
{
	RuntimeReadOnly UMETA(DisplayName = "运行观察态"),
	DraftEditing UMETA(DisplayName = "编辑草稿态")
};

USTRUCT(BlueprintType)
struct TRAFFICSIM_API FRoadSplineSample
{
	GENERATED_BODY()

	UPROPERTY(BlueprintReadOnly, Category = "RoadProcedural")
	FVector WorldPos = FVector::ZeroVector;

	UPROPERTY(BlueprintReadOnly, Category = "RoadProcedural")
	FVector Forward = FVector::ForwardVector;

	UPROPERTY(BlueprintReadOnly, Category = "RoadProcedural")
	FVector Right = FVector::RightVector;

	UPROPERTY(BlueprintReadOnly, Category = "RoadProcedural")
	FVector Up = FVector::UpVector;

	/** 沿路段起点到当前点的累积物理弧长（米）。 */
	UPROPERTY(BlueprintReadOnly, Category = "RoadProcedural")
	float AccumDistM = 0.0f;

	/** 在整条路段曲线上的归一化弧长进度 [0, 1]。 */
	UPROPERTY(BlueprintReadOnly, Category = "RoadProcedural")
	float SegmentLocalT = 0.0f;
};

USTRUCT(BlueprintType)
struct TRAFFICSIM_API FRoadLaneSlotProjection
{
	GENERATED_BODY()

	/** 在 FZoneLaneProfile::Lanes 中的下标。 */
	UPROPERTY(BlueprintReadOnly, Category = "RoadProcedural")
	int32 ProfileLaneIndex = INDEX_NONE;

	UPROPERTY(BlueprintReadOnly, Category = "RoadProcedural")
	EZoneLaneDirection Direction = EZoneLaneDirection::Forward;

	UPROPERTY(BlueprintReadOnly, Category = "RoadProcedural")
	float WidthCm = 350.0f;

	/** 沿 +Right -> -Right 的归一化横向坐标区间 [0, 1]。 */
	UPROPERTY(BlueprintReadOnly, Category = "RoadProcedural")
	float VMin = 0.0f;

	UPROPERTY(BlueprintReadOnly, Category = "RoadProcedural")
	float VMax = 0.0f;

	UPROPERTY(BlueprintReadOnly, Category = "RoadProcedural")
	float VCenter = 0.0f;

	/** 进口道物理槽位 0-based 下标（仅 Forward 方向有效，否则 INDEX_NONE）。 */
	UPROPERTY(BlueprintReadOnly, Category = "RoadProcedural")
	int32 SlotIndex = INDEX_NONE;

	/** 面向路口从左到右的 1-based 显示编号（DisplayIndex = ForwardCount - SlotIndex）。 */
	UPROPERTY(BlueprintReadOnly, Category = "RoadProcedural")
	int32 DisplayIndex = INDEX_NONE;
};

USTRUCT(BlueprintType)
struct TRAFFICSIM_API FRoadSegmentTopology
{
	GENERATED_BODY()

	UPROPERTY(BlueprintReadOnly, Category = "RoadProcedural")
	int32 SnapshotIndex = INDEX_NONE;

	UPROPERTY(BlueprintReadOnly, Category = "RoadProcedural")
	int32 ZoneIndex = INDEX_NONE;

	UPROPERTY(BlueprintReadOnly, Category = "RoadProcedural")
	float TotalWidthCm = 0.0f;

	UPROPERTY(BlueprintReadOnly, Category = "RoadProcedural")
	float TotalLengthM = 0.0f;

	UPROPERTY(BlueprintReadOnly, Category = "RoadProcedural")
	bool bIsElevated = false;

	UPROPERTY(BlueprintReadOnly, Category = "RoadProcedural")
	bool bHasBridgeTruss = false;

	UPROPERTY(BlueprintReadOnly, Category = "RoadProcedural")
	bool bHasMedianFence = false;

	UPROPERTY(BlueprintReadOnly, Category = "RoadProcedural")
	bool bHasCNGantry = false;

	/** 双黄线/中央分隔带归一化区间；纯单行道设为 (-1, -1)。 */
	UPROPERTY(BlueprintReadOnly, Category = "RoadProcedural")
	float DividerVMin = -1.0f;

	UPROPERTY(BlueprintReadOnly, Category = "RoadProcedural")
	float DividerVMax = -1.0f;

	UPROPERTY()
	FZoneLaneProfile EffectiveProfile;

	UPROPERTY(BlueprintReadOnly, Category = "RoadProcedural")
	TArray<FRoadSplineSample> Samples;

	UPROPERTY(BlueprintReadOnly, Category = "RoadProcedural")
	TArray<FRoadLaneSlotProjection> LaneProjections;

	UPROPERTY(BlueprintReadOnly, Category = "RoadProcedural")
	int32 StartPolygonSnapIdx = INDEX_NONE;

	UPROPERTY(BlueprintReadOnly, Category = "RoadProcedural")
	int32 StartEntryId = INDEX_NONE;

	UPROPERTY(BlueprintReadOnly, Category = "RoadProcedural")
	int32 EndPolygonSnapIdx = INDEX_NONE;

	UPROPERTY(BlueprintReadOnly, Category = "RoadProcedural")
	int32 EndEntryId = INDEX_NONE;
};

USTRUCT(BlueprintType)
struct TRAFFICSIM_API FIntersectionEdgeAnchor
{
	GENERATED_BODY()

	UPROPERTY(BlueprintReadOnly, Category = "RoadProcedural")
	int32 EntryId = INDEX_NONE;

	UPROPERTY(BlueprintReadOnly, Category = "RoadProcedural")
	FVector CenterPos = FVector::ZeroVector;

	/** 指向路口内部的前向向量。 */
	UPROPERTY(BlueprintReadOnly, Category = "RoadProcedural")
	FVector IntoPolyForward = FVector::ForwardVector;

	UPROPERTY(BlueprintReadOnly, Category = "RoadProcedural")
	FVector RightDir = FVector::RightVector;

	UPROPERTY(BlueprintReadOnly, Category = "RoadProcedural")
	FVector UpDir = FVector::UpVector;

	UPROPERTY(BlueprintReadOnly, Category = "RoadProcedural")
	float TotalWidthCm = 0.0f;

	UPROPERTY(BlueprintReadOnly, Category = "RoadProcedural")
	FVector LeftCornerPos = FVector::ZeroVector;

	UPROPERTY(BlueprintReadOnly, Category = "RoadProcedural")
	FVector RightCornerPos = FVector::ZeroVector;

	UPROPERTY(BlueprintReadOnly, Category = "RoadProcedural")
	int32 ConnectedSplineSnapIdx = INDEX_NONE;

	UPROPERTY(BlueprintReadOnly, Category = "RoadProcedural")
	bool bConnectedAtSplineEnd = false;

	UPROPERTY()
	FZoneLaneProfile EffectiveProfile;

	UPROPERTY(BlueprintReadOnly, Category = "RoadProcedural")
	TArray<FRoadLaneSlotProjection> LaneProjections;
};

USTRUCT(BlueprintType)
struct TRAFFICSIM_API FIntersectionCornerArc
{
	GENERATED_BODY()

	UPROPERTY(BlueprintReadOnly, Category = "RoadProcedural")
	int32 FromEntryId = INDEX_NONE;

	UPROPERTY(BlueprintReadOnly, Category = "RoadProcedural")
	int32 ToEntryId = INDEX_NONE;

	UPROPERTY(BlueprintReadOnly, Category = "RoadProcedural")
	TArray<FVector> ArcPoints;
};

USTRUCT(BlueprintType)
struct TRAFFICSIM_API FIntersectionPolygonTopology
{
	GENERATED_BODY()

	UPROPERTY(BlueprintReadOnly, Category = "RoadProcedural")
	int32 SnapshotIndex = INDEX_NONE;

	UPROPERTY(BlueprintReadOnly, Category = "RoadProcedural")
	int32 ZoneIndex = INDEX_NONE;

	UPROPERTY(BlueprintReadOnly, Category = "RoadProcedural")
	FVector CenterPos = FVector::ZeroVector;

	UPROPERTY(BlueprintReadOnly, Category = "RoadProcedural")
	float BaseZ = 0.0f;

	UPROPERTY(BlueprintReadOnly, Category = "RoadProcedural")
	TArray<FIntersectionEdgeAnchor> Edges;

	UPROPERTY(BlueprintReadOnly, Category = "RoadProcedural")
	TArray<FVector> BoundaryPolygonWorld;

	UPROPERTY(BlueprintReadOnly, Category = "RoadProcedural")
	TArray<FIntersectionCornerArc> CornerArcs;
};

/** 2 点 LaneProfile 构成的路段渠化平滑过渡段拓扑（排除在真路口之外）。 */
USTRUCT(BlueprintType)
struct TRAFFICSIM_API FRoadTransitionTopology
{
	GENERATED_BODY()

	UPROPERTY(BlueprintReadOnly, Category = "RoadProcedural")
	int32 SnapshotIndex = INDEX_NONE;

	UPROPERTY(BlueprintReadOnly, Category = "RoadProcedural")
	int32 ZoneIndex = INDEX_NONE;

	UPROPERTY(BlueprintReadOnly, Category = "RoadProcedural")
	float TotalWidthCm = 0.0f;

	UPROPERTY(BlueprintReadOnly, Category = "RoadProcedural")
	float TotalLengthM = 0.0f;

	UPROPERTY(BlueprintReadOnly, Category = "RoadProcedural")
	bool bIsElevated = false;

	/** 起点端双黄线归一化区间 [0,1]（-1 表示单行无双黄线） */
	UPROPERTY(BlueprintReadOnly, Category = "RoadProcedural")
	float StartDividerVMin = -1.0f;

	UPROPERTY(BlueprintReadOnly, Category = "RoadProcedural")
	float StartDividerVMax = -1.0f;

	/** 终点端双黄线归一化区间 [0,1]（已换算至与起点相同的推进方向与 +Right->-Right 坐标系） */
	UPROPERTY(BlueprintReadOnly, Category = "RoadProcedural")
	float EndDividerVMin = -1.0f;

	UPROPERTY(BlueprintReadOnly, Category = "RoadProcedural")
	float EndDividerVMax = -1.0f;

	UPROPERTY()
	FZoneLaneProfile StartProfile;

	UPROPERTY()
	FZoneLaneProfile EndProfile;

	UPROPERTY(BlueprintReadOnly, Category = "RoadProcedural")
	TArray<FRoadSplineSample> Samples;
};

USTRUCT(BlueprintType)
struct TRAFFICSIM_API FRoadLinkGroupRecord
{
	GENERATED_BODY()

	UPROPERTY(BlueprintReadOnly, Category = "RoadProcedural")
	int32 SplineSnapshotIndex = INDEX_NONE;

	UPROPERTY(BlueprintReadOnly, Category = "RoadProcedural")
	int32 SplineZoneIndex = INDEX_NONE;

	UPROPERTY(BlueprintReadOnly, Category = "RoadProcedural")
	int32 StartPolygonSnapIdx = INDEX_NONE;

	UPROPERTY(BlueprintReadOnly, Category = "RoadProcedural")
	int32 StartEntryId = INDEX_NONE;

	UPROPERTY(BlueprintReadOnly, Category = "RoadProcedural")
	int32 EndPolygonSnapIdx = INDEX_NONE;

	UPROPERTY(BlueprintReadOnly, Category = "RoadProcedural")
	int32 EndEntryId = INDEX_NONE;
};

/** 关联路段组 O(1) 双向拓扑索引。 */
USTRUCT(BlueprintType)
struct TRAFFICSIM_API FRoadLinkGroupRegistry
{
	GENERATED_BODY()

	void Reset()
	{
		Records.Reset();
		SplineToRecordIndex.Reset();
		PolygonEdgeToSplineSnap.Reset();
	}

	void RegisterRecord(const FRoadLinkGroupRecord& Record)
	{
		const int32 RecordIdx = Records.Add(Record);
		SplineToRecordIndex.Add(Record.SplineSnapshotIndex, RecordIdx);
		if (Record.StartPolygonSnapIdx != INDEX_NONE && Record.StartEntryId != INDEX_NONE)
		{
			PolygonEdgeToSplineSnap.Add(FIntPoint(Record.StartPolygonSnapIdx, Record.StartEntryId), Record.SplineSnapshotIndex);
		}
		if (Record.EndPolygonSnapIdx != INDEX_NONE && Record.EndEntryId != INDEX_NONE)
		{
			PolygonEdgeToSplineSnap.Add(FIntPoint(Record.EndPolygonSnapIdx, Record.EndEntryId), Record.SplineSnapshotIndex);
		}
	}

	int32 FindSplineForPolygonEdge(const int32 PolySnapIdx, const int32 EntryId) const
	{
		if (const int32* Found = PolygonEdgeToSplineSnap.Find(FIntPoint(PolySnapIdx, EntryId)))
		{
			return *Found;
		}
		return INDEX_NONE;
	}

	const FRoadLinkGroupRecord* FindRecordForSpline(const int32 SplineSnapIdx) const
	{
		if (const int32* RecordIdx = SplineToRecordIndex.Find(SplineSnapIdx))
		{
			return Records.IsValidIndex(*RecordIdx) ? &Records[*RecordIdx] : nullptr;
		}
		return nullptr;
	}

	UPROPERTY(BlueprintReadOnly, Category = "RoadProcedural")
	TArray<FRoadLinkGroupRecord> Records;

private:
	TMap<int32, int32> SplineToRecordIndex;
	TMap<FIntPoint, int32> PolygonEdgeToSplineSnap;
};

/** M_Road_Asphalt_Param 的 16 个 CustomPrimitiveData 浮点槽位封装。 */
USTRUCT(BlueprintType)
struct TRAFFICSIM_API FRoadMarkingCPDValues
{
	GENERATED_BODY()

	static constexpr int32 CPD_TotalWidthCm = 0;
	static constexpr int32 CPD_SlotCount = 1;
	static constexpr int32 CPD_DividerVMin = 2;
	static constexpr int32 CPD_DividerVMax = 3;
	static constexpr int32 CPD_StartStopLineVMin = 4;
	static constexpr int32 CPD_StartStopLineVMax = 5;
	static constexpr int32 CPD_EndStopLineVMin = 6;
	static constexpr int32 CPD_EndStopLineVMax = 7;
	static constexpr int32 CPD_SegmentLengthM = 8;
	static constexpr int32 CPD_SolidLaneBoundaryBits = 9;
	static constexpr int32 CPD_SpecialBusLaneBits = 10;
	static constexpr int32 CPD_DraftHighlightAlpha = 11;
	static constexpr int32 CPD_WaitHeatmapIntensity = 12;
	static constexpr int32 CPD_VariableLaneBits = 13;
	static constexpr int32 CPD_ChunkStartArcM = 14;
	static constexpr int32 CPD_ChunkLengthM = 15;
	static constexpr int32 NumCPDSlots = 16;

	float Values[NumCPDSlots] = {
		1400.0f, 4.0f, 0.5f, 0.5f,
		-1.0f, -1.0f, -1.0f, -1.0f,
		40.0f, 0.0f, 0.0f, 0.0f,
		0.0f, 0.0f, 0.0f, 4.0f
	};
};

/** 严禁对 ETurnType 与 FZoneLaneSlotType 做整数强转（AGENTS.md §6.2）。 */
FORCEINLINE ETurnType ConvertSlotTypeToSignalTurnType(const FZoneLaneSlotType InSlotType)
{
	switch (InSlotType)
	{
	case FZoneLaneSlotType::Straight:
		return ETurnType::Straight;
	case FZoneLaneSlotType::LeftTurn:
	case FZoneLaneSlotType::TurnAround:
		return ETurnType::LeftTurn;
	case FZoneLaneSlotType::RightTurn:
		return ETurnType::RightTurn;
	default:
		return ETurnType::Straight;
	}
}

/** 路段附加特殊车道掩码（供 L2 CPD 与 L3a/L3b 共同消费）。 */
USTRUCT(BlueprintType)
struct TRAFFICSIM_API FRoadSegmentSpecialMasks
{
	GENERATED_BODY()

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RoadProcedural")
	int32 BusLaneBits = 0;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "RoadProcedural")
	int32 VariableLaneBits = 0;
};

/** L3a 路面离散标符统计（供调试与 Automation 核验）。 */
USTRUCT(BlueprintType)
struct TRAFFICSIM_API FRoadSurfaceMarkingStats
{
	GENERATED_BODY()

	UPROPERTY(BlueprintReadOnly, Category = "RoadProcedural")
	int32 TurnArrowCount = 0;

	UPROPERTY(BlueprintReadOnly, Category = "RoadProcedural")
	int32 WarningTurnArrowCount = 0;

	UPROPERTY(BlueprintReadOnly, Category = "RoadProcedural")
	int32 LaneNumberCount = 0;

	UPROPERTY(BlueprintReadOnly, Category = "RoadProcedural")
	int32 CrosswalkBarCount = 0;

	UPROPERTY(BlueprintReadOnly, Category = "RoadProcedural")
	int32 BusLaneMarkCount = 0;

	UPROPERTY(BlueprintReadOnly, Category = "RoadProcedural")
	int32 VariableSawtoothCount = 0;

	UPROPERTY(BlueprintReadOnly, Category = "RoadProcedural")
	int32 WaitBoxDashCount = 0;

	UPROPERTY(BlueprintReadOnly, Category = "RoadProcedural")
	int32 WaitBoxStopLineCount = 0;
};

/** L3b 中国路口模组化设施统计。 */
USTRUCT(BlueprintType)
struct TRAFFICSIM_API FCNRoadFacilityStats
{
	GENERATED_BODY()

	UPROPERTY(BlueprintReadOnly, Category = "RoadProcedural")
	int32 MedianFenceCount = 0;

	UPROPERTY(BlueprintReadOnly, Category = "RoadProcedural")
	int32 MedianFenceEndCapCount = 0;

	UPROPERTY(BlueprintReadOnly, Category = "RoadProcedural")
	int32 GantryGroupCount = 0;

	UPROPERTY(BlueprintReadOnly, Category = "RoadProcedural")
	int32 GantryCrossbeamCount = 0;

	UPROPERTY(BlueprintReadOnly, Category = "RoadProcedural")
	int32 GantryPostCount = 0;

	UPROPERTY(BlueprintReadOnly, Category = "RoadProcedural")
	int32 StaticLaneSignCount = 0;

	UPROPERTY(BlueprintReadOnly, Category = "RoadProcedural")
	int32 VariableLEDSignCount = 0;

	UPROPERTY(BlueprintReadOnly, Category = "RoadProcedural")
	int32 EnforcementCameraCount = 0;

	UPROPERTY(BlueprintReadOnly, Category = "RoadProcedural")
	int32 StrobeLightCount = 0;

	UPROPERTY(BlueprintReadOnly, Category = "RoadProcedural")
	int32 DomePTZCount = 0;

	UPROPERTY(BlueprintReadOnly, Category = "RoadProcedural")
	int32 SignalPoleCount = 0;

	UPROPERTY(BlueprintReadOnly, Category = "RoadProcedural")
	int32 SignalHeadCount = 0;

	UPROPERTY(BlueprintReadOnly, Category = "RoadProcedural")
	int32 RoadsideSignCount = 0;

	UPROPERTY(BlueprintReadOnly, Category = "RoadProcedural")
	float MinGantryClearanceCm = 0.0f;
};

/** L1 路基进阶构件统计（CurbCut 缓坡 / 匝道防眩墙 / 分流鼻岛 / 钢桁架桥）。 */
USTRUCT(BlueprintType)
struct TRAFFICSIM_API FRoadBaseMeshStats
{
	GENERATED_BODY()

	UPROPERTY(BlueprintReadOnly, Category = "RoadProcedural")
	int32 SidewalkRampCount = 0;

	UPROPERTY(BlueprintReadOnly, Category = "RoadProcedural")
	int32 ElevatedRampWallCount = 0;

	UPROPERTY(BlueprintReadOnly, Category = "RoadProcedural")
	int32 GoreIslandCount = 0;

	UPROPERTY(BlueprintReadOnly, Category = "RoadProcedural")
	int32 BridgeTrussCount = 0;
};

/** 建筑避让禁建盒（供 L4 街区/建筑生成层排斥占用区域）。 */
USTRUCT(BlueprintType)
struct TRAFFICSIM_API FRoadExclusionBox
{
	GENERATED_BODY()

	UPROPERTY(BlueprintReadOnly, Category = "RoadProcedural")
	int32 SegmentSnapshotIndex = INDEX_NONE;

	UPROPERTY(BlueprintReadOnly, Category = "RoadProcedural")
	int32 IntersectionSnapshotIndex = INDEX_NONE;

	UPROPERTY(BlueprintReadOnly, Category = "RoadProcedural")
	FBox WorldBounds = FBox(ForceInit);

	UPROPERTY(BlueprintReadOnly, Category = "RoadProcedural")
	FVector Center = FVector::ZeroVector;

	UPROPERTY(BlueprintReadOnly, Category = "RoadProcedural")
	FVector Extent = FVector::ZeroVector;

	UPROPERTY(BlueprintReadOnly, Category = "RoadProcedural")
	bool bIsElevated = false;
};

/** 停止线/信号灯与地面箭头视线净空保卫区（AGENTS.md §4 视线无遮挡红线）。 */
USTRUCT(BlueprintType)
struct TRAFFICSIM_API FRoadSightlineKeepOutZone
{
	GENERATED_BODY()

	UPROPERTY(BlueprintReadOnly, Category = "RoadProcedural")
	int32 IntersectionZoneIndex = INDEX_NONE;

	UPROPERTY(BlueprintReadOnly, Category = "RoadProcedural")
	int32 EntryId = INDEX_NONE;

	UPROPERTY(BlueprintReadOnly, Category = "RoadProcedural")
	FVector StopLineCenter = FVector::ZeroVector;

	UPROPERTY(BlueprintReadOnly, Category = "RoadProcedural")
	FVector LookForward = FVector::ForwardVector;

	UPROPERTY(BlueprintReadOnly, Category = "RoadProcedural")
	float KeepOutRadiusCm = 600.0f;

	UPROPERTY(BlueprintReadOnly, Category = "RoadProcedural")
	FBox KeepOutBounds = FBox(ForceInit);
};

/** 信号灯灯盘自发光图集语义状态（严格对齐 T_TL_SignalFaces_Atlas 4x4 槽位 0..11）。 */
UENUM(BlueprintType)
enum class EProceduralSignalVisualState : uint8
{
	RedFull = 0 UMETA(DisplayName = "满盘红灯"),
	YellowFull = 1 UMETA(DisplayName = "满盘黄灯"),
	GreenFull = 2 UMETA(DisplayName = "满盘绿灯"),
	Off = 3 UMETA(DisplayName = "熄灭/夜间"),
	GreenStraightArrow = 4 UMETA(DisplayName = "直行绿箭头"),
	GreenLeftArrow = 5 UMETA(DisplayName = "左转绿箭头"),
	GreenRightArrow = 6 UMETA(DisplayName = "右转绿箭头"),
	GreenUTurn = 7 UMETA(DisplayName = "掉头绿箭头"),
	RedStraightArrow = 8 UMETA(DisplayName = "直行红箭头"),
	RedLeftArrow = 9 UMETA(DisplayName = "左转红箭头"),
	PedRed = 10 UMETA(DisplayName = "行人红灯"),
	PedGreen = 11 UMETA(DisplayName = "行人绿灯")
};

FORCEINLINE int32 MapSignalStateToAtlasIndex(const EProceduralSignalVisualState State)
{
	return FMath::Clamp(static_cast<int32>(State), 0, 11);
}

/** 3D 横三联信号灯组图形模式（对齐 GB 14886-2016：0=满屏圆饼, 1=直行上箭头, 2=左转向左箭头, 3=右转向右箭头）。 */
UENUM(BlueprintType)
enum class EProceduralSignalHeadSymbol : uint8
{
	FullCircle = 0 UMETA(DisplayName = "满屏圆饼"),
	StraightArrow = 1 UMETA(DisplayName = "直行箭头"),
	LeftArrow = 2 UMETA(DisplayName = "左转箭头"),
	RightArrow = 3 UMETA(DisplayName = "右转箭头")
};

/** 路口信号灯箱排布朝向策略（GB 14886-2016 同路口统一横排或竖排，均严格按 红→黄→绿 顺序）。 */
UENUM(BlueprintType)
enum class EProceduralSignalOrientationMode : uint8
{
	AutoRandom = 0 UMETA(DisplayName = "按路口确定性随机(横/竖)"),
	ForceHorizontal = 1 UMETA(DisplayName = "强制全部横排三联"),
	ForceVertical = 2 UMETA(DisplayName = "强制全部竖排三联")
};

/** 程序化信号灯与路口边的语义绑定记录。 */
USTRUCT(BlueprintType)
struct TRAFFICSIM_API FProceduralSignalHeadBinding
{
	GENERATED_BODY()

	UPROPERTY(BlueprintReadOnly, Category = "RoadProcedural")
	int32 IntersectionZoneIndex = INDEX_NONE;

	UPROPERTY(BlueprintReadOnly, Category = "RoadProcedural")
	int32 EntryId = INDEX_NONE;

	UPROPERTY(BlueprintReadOnly, Category = "RoadProcedural")
	ETurnType SignalTurnType = ETurnType::Straight;

	UPROPERTY(BlueprintReadOnly, Category = "RoadProcedural")
	EProceduralSignalHeadSymbol HeadSymbol = EProceduralSignalHeadSymbol::FullCircle;

	UPROPERTY(BlueprintReadOnly, Category = "RoadProcedural")
	bool bUseVerticalHead = false;

	UPROPERTY(BlueprintReadOnly, Category = "RoadProcedural")
	int32 HeadInstanceIndex = INDEX_NONE;

	UPROPERTY(BlueprintReadOnly, Category = "RoadProcedural")
	int32 LensIndicatorInstanceIndex = INDEX_NONE;

	UPROPERTY(BlueprintReadOnly, Category = "RoadProcedural")
	EProceduralSignalVisualState CurrentVisualState = EProceduralSignalVisualState::Off;

	UPROPERTY(BlueprintReadOnly, Category = "RoadProcedural")
	FTransform WorldTransform = FTransform::Identity;
};

/** 每条路口进口边对应的 3D 主倒计时器与俯视角 HUD 锚点绑定记录。 */
USTRUCT(BlueprintType)
struct TRAFFICSIM_API FProceduralSignalCountdownBinding
{
	GENERATED_BODY()

	UPROPERTY(BlueprintReadOnly, Category = "RoadProcedural")
	int32 IntersectionZoneIndex = INDEX_NONE;

	UPROPERTY(BlueprintReadOnly, Category = "RoadProcedural")
	int32 EntryId = INDEX_NONE;

	UPROPERTY(BlueprintReadOnly, Category = "RoadProcedural")
	int32 CombinedAllowedTurns = 0;

	UPROPERTY(BlueprintReadOnly, Category = "RoadProcedural")
	int32 CountdownInstanceIndex = INDEX_NONE;

	UPROPERTY(BlueprintReadOnly, Category = "RoadProcedural")
	FVector HUDAnchorWorldPos = FVector::ZeroVector;

	UPROPERTY(BlueprintReadOnly, Category = "RoadProcedural")
	int32 LastDisplayedSeconds = -2;

	UPROPERTY(BlueprintReadOnly, Category = "RoadProcedural")
	ELaneSignalState LastDisplayedState = ELaneSignalState::Uncontrolled;
};

/** T_CN_VariableLaneLED_Atlas (4x2) 显式图集索引映射。 */
FORCEINLINE int32 MapTurnMaskToVariableLEDIndex(const int32 AllowedTurns, const bool bIsBusLane)
{
	if (bIsBusLane)
	{
		return 7;
	}

	const int32 Masked = AllowedTurns & 0xF;
	switch (Masked)
	{
	case 0: return 6; // 红 X 禁入
	case 1: return 0; // 直
	case 2: return 1; // 左
	case 4: return 2; // 右
	case 8: return 3; // 掉头
	case 3: return 4; // 直+左
	case 5: return 5; // 直+右
	default:
		if ((Masked & 1) != 0) return 0;
		if ((Masked & 2) != 0) return 1;
		return 6;
	}
}

/** L4 街区默认建筑风格分区主题。 */
UENUM(BlueprintType)
enum class EProceduralDistrictTheme : uint8
{
	Mixed UMETA(DisplayName = "混合分区(自动按街区格划分住宅/商业/工业)"),
	Residential UMETA(DisplayName = "美式西海岸红瓦住宅区"),
	Commercial UMETA(DisplayName = "条纹雨篷商业街区"),
	Industrial UMETA(DisplayName = "锯齿厂房工业区")
};

/** L4 单个地块的手动语义覆写（优先于随机 Seed）。 */
UENUM(BlueprintType)
enum class EProceduralLotOverrideKind : uint8
{
	Auto UMETA(DisplayName = "按Seed自动生成"),
	EmptyPlaza UMETA(DisplayName = "保留硬质空地广场"),
	ResidentialHouse UMETA(DisplayName = "强制住宅建筑"),
	CommercialShop UMETA(DisplayName = "强制商业街铺"),
	IndustrialFactory UMETA(DisplayName = "强制工业厂房"),
	CivicApartment UMETA(DisplayName = "地标: 公寓大楼"),
	CivicHospital UMETA(DisplayName = "地标: 社区医院"),
	CivicSchool UMETA(DisplayName = "地标: 中小学校门"),
	PocketPark UMETA(DisplayName = "地标: 街角口袋公园")
};

/** L4 沿路建筑与街景生成统计。 */
USTRUCT(BlueprintType)
struct TRAFFICSIM_API FRoadsideDistrictStats
{
	GENERATED_BODY()

	UPROPERTY(BlueprintReadOnly, Category = "RoadProcedural|District")
	int32 LotCount = 0;

	UPROPERTY(BlueprintReadOnly, Category = "RoadProcedural|District")
	int32 BuildingCount = 0;

	UPROPERTY(BlueprintReadOnly, Category = "RoadProcedural|District")
	int32 ResidentialCount = 0;

	UPROPERTY(BlueprintReadOnly, Category = "RoadProcedural|District")
	int32 CommercialCount = 0;

	UPROPERTY(BlueprintReadOnly, Category = "RoadProcedural|District")
	int32 IndustrialCount = 0;

	UPROPERTY(BlueprintReadOnly, Category = "RoadProcedural|District")
	int32 CivicOrParkCount = 0;

	UPROPERTY(BlueprintReadOnly, Category = "RoadProcedural|District")
	int32 StreetLampCount = 0;

	UPROPERTY(BlueprintReadOnly, Category = "RoadProcedural|District")
	int32 StreetTreeCount = 0;

	UPROPERTY(BlueprintReadOnly, Category = "RoadProcedural|District")
	int32 TreeBaseCount = 0;

	UPROPERTY(BlueprintReadOnly, Category = "RoadProcedural|District")
	int32 BenchCount = 0;

	UPROPERTY(BlueprintReadOnly, Category = "RoadProcedural|District")
	int32 TrashBinCount = 0;

	UPROPERTY(BlueprintReadOnly, Category = "RoadProcedural|District")
	int32 BusShelterCount = 0;

	UPROPERTY(BlueprintReadOnly, Category = "RoadProcedural|District")
	int32 SkippedByExclusionCount = 0;
};

/** 按 100cm 网格量化世界坐标作为地块哈希键。 */
FORCEINLINE FIntPoint QuantizeLotWorldXY(const FVector& WorldPos)
{
	return FIntPoint(FMath::RoundToInt(WorldPos.X * 0.01f), FMath::RoundToInt(WorldPos.Y * 0.01f));
}

/** 计算与路段遍历顺序无关的地块确定性种子。 */
FORCEINLINE int32 ComputeDeterministicLotSeed(const int32 DistrictSeed, const FIntPoint& QuantizedLotXY, const int32 SideSign)
{
	uint32 H = static_cast<uint32>(DistrictSeed) * 0x9E3779B1u + 0x85EBCA6Bu;
	H ^= static_cast<uint32>(QuantizedLotXY.X) * 0xC2B2AE35u;
	H = (H << 13) | (H >> 19);
	H = H * 5u + 0xE6546B64u;
	H ^= static_cast<uint32>(QuantizedLotXY.Y) * 0x27D4EB2Fu;
	H = (H << 15) | (H >> 17);
	H ^= static_cast<uint32>(SideSign >= 0 ? 1u : 2u) * 0x165667B1u;
	H ^= H >> 16;
	H *= 0x85EBCA6Bu;
	H ^= H >> 13;
	H *= 0xC2B2AE35u;
	H ^= H >> 16;
	return static_cast<int32>(H & 0x7FFFFFFFu);
}
