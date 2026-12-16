// Fill out your copyright notice in the Description page of Project Settings.

#pragma once

#include "CoreMinimal.h"
#include "ZoneGraphTypes.h"
#include "ZGVisualizeTypes.generated.h"

/** 绘制风格预设：只是"写一组图层 + 参数"的快捷方式，应用后仍可单独开关任意图层。 */
UENUM(BlueprintType)
enum class EZGVisualizeDrawStyle : uint8
{
	NetworkOnly				UMETA(DisplayName = "Network Only"),
	NetworkAndIntersections	UMETA(DisplayName = "Network + Intersections"),
	IntersectionsOnly		UMETA(DisplayName = "Intersections Only"),
	DebugFull				UMETA(DisplayName = "Debug Full"),
};

/** 可独立开关的绘制图层。渲染器真正消费的就是这个位掩码（风格只是它的预设）。 */
UENUM(BlueprintType, meta = (Bitflags, UseEnumValuesAsMaskValuesInEditor = "true"))
enum class EZGVisualizeLayer : uint8
{
	None				= 0,
	ZoneBoundary		= 1 << 0,
	LaneCenterlines		= 1 << 1,
	LaneDetails			= 1 << 2,
	EdgeAnchors			= 1 << 3,
	SelectionHighlight	= 1 << 4,
	IntersectionOnly	= 1 << 5,
};
ENUM_CLASS_FLAGS(EZGVisualizeLayer)

UENUM(BlueprintType)
enum class EZGVisualizeColorMode : uint8
{
	ByZoneTag			UMETA(DisplayName = "By Zone Tag"),
	ByZoneIndex			UMETA(DisplayName = "By Zone Index"),
	ByEdgeIndex			UMETA(DisplayName = "By Edge Index"),
	Uniform				UMETA(DisplayName = "Uniform"),
};

USTRUCT(BlueprintType)
struct TRAFFICSIM_API FZGVisualizeSettings
{
	GENERATED_BODY()

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Style")
	EZGVisualizeDrawStyle DrawStyle = EZGVisualizeDrawStyle::NetworkAndIntersections;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Style", meta = (Bitmask, BitmaskEnum = "/Script/TrafficSIm.EZGVisualizeLayer"))
	int32 Layers = (int32)EZGVisualizeLayer::ZoneBoundary | (int32)EZGVisualizeLayer::LaneCenterlines | (int32)EZGVisualizeLayer::SelectionHighlight;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Style")
	EZGVisualizeColorMode ColorMode = EZGVisualizeColorMode::ByZoneTag;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Style")
	float BoundaryThickness = 2.0f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Style")
	float LaneThickness = 2.0f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Style")
	float SelectionThickness = 8.0f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Style")
	float EdgeAnchorSize = 120.0f;

	/** 车道中心线上是否画方向箭头（画在中点，指向车道的行驶方向）。 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Style")
	bool bDrawLaneArrows = true;

	/** 方向箭头的翼长（厘米）。 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Style")
	float LaneArrowSize = 60.0f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Style")
	FLinearColor UniformColor = FLinearColor(0.0f, 1.0f, 0.3f, 1.0f);

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Style")
	FLinearColor HighlightColor = FLinearColor(1.0f, 0.85f, 0.1f, 1.0f);

	/** 把线抬离路面多少厘米；路口标记的锚点也跟着抬，两者保持在同一高度面。 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Style")
	float WorldZOffset = 15.0f;

	/** 打开后线条忽略深度测试，穿过建筑也能看见。 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Style")
	bool bDrawThroughGeometry = false;

	EZGVisualizeLayer GetLayers() const { return (EZGVisualizeLayer)Layers; }

	bool HasLayer(const EZGVisualizeLayer Layer) const { return EnumHasAnyFlags(GetLayers(), Layer); }

	void SetLayer(const EZGVisualizeLayer Layer, const bool bEnabled)
	{
		if (bEnabled)
		{
			Layers |= (int32)Layer;
		}
		else
		{
			Layers &= ~(int32)Layer;
		}
	}

	/** 按预设重写 Layers（以及配套的粗细/颜色参数）。 */
	void ApplyStylePreset(const EZGVisualizeDrawStyle NewStyle)
	{
		DrawStyle = NewStyle;

		const int32 IntersectionLayer = (int32)EZGVisualizeLayer::IntersectionOnly;
		const int32 NetworkLayers = (int32)EZGVisualizeLayer::ZoneBoundary | (int32)EZGVisualizeLayer::LaneCenterlines;

		switch (NewStyle)
		{
		case EZGVisualizeDrawStyle::NetworkOnly:
			Layers = NetworkLayers;
			break;

		case EZGVisualizeDrawStyle::NetworkAndIntersections:
			Layers = NetworkLayers | (int32)EZGVisualizeLayer::SelectionHighlight;
			break;

		case EZGVisualizeDrawStyle::IntersectionsOnly:
			Layers = IntersectionLayer | (int32)EZGVisualizeLayer::SelectionHighlight;
			break;

		case EZGVisualizeDrawStyle::DebugFull:
			Layers = NetworkLayers | IntersectionLayer | (int32)EZGVisualizeLayer::LaneDetails
				| (int32)EZGVisualizeLayer::EdgeAnchors | (int32)EZGVisualizeLayer::SelectionHighlight;
			break;
		}
	}
};

USTRUCT(BlueprintType)
struct TRAFFICSIM_API FZGVizDraftValidationResult
{
	GENERATED_BODY()

	UPROPERTY(BlueprintReadOnly, Category = "Road Edit")
	bool bHasResult = false;

	UPROPERTY(BlueprintReadOnly, Category = "Road Edit")
	bool bSucceeded = false;

	UPROPERTY(BlueprintReadOnly, Category = "Road Edit")
	bool bPreviewDrawn = false;

	UPROPERTY(BlueprintReadOnly, Category = "Road Edit")
	FString Error;

	UPROPERTY(BlueprintReadOnly, Category = "Road Edit")
	int32 ZoneCount = 0;

	UPROPERTY(BlueprintReadOnly, Category = "Road Edit")
	int32 LaneCount = 0;

	UPROPERTY(BlueprintReadOnly, Category = "Road Edit")
	int32 LinkCount = 0;
};

/**
 * 某条边上的一条**物理入口车道**（可能没有 SlotTypes[EdgeIndex].LaneSlots 条目）。
 *
 * 面板按这个建行，而不是按连接路径 —— 一条物理车道会分叉成多条 FZoneLaneData
 * （直行/左转/右转各一条），按路径列会让用户以为那是多条车道，而且改其中一行
 * 实际改的是同一条物理车道的约束，多行会一起变。
 */
USTRUCT(BlueprintType)
struct TRAFFICSIM_API FZGVisualizeSlotEntry
{
	GENERATED_BODY()

	/** 在 SlotTypes[EdgeIndex].LaneSlots 里的下标 —— **数据下标**，写回约束时用它。
	 *  注意它的几何顺序是从右往左：ZoneShapeUtilities.cpp 里车道位置按
	 *  Lerp(SourceLaneRight, SourceLaneLeft, frac) 铺，frac 从 0 递增，所以下标 0 在最右侧。 */
	UPROPERTY(BlueprintReadOnly, Category = "Slot")
	int32 SlotIndex = INDEX_NONE;

	/** 面向路口时从左向右数，DisplayIndex = ForwardLaneCount - SlotIndex（最左侧为 1 号）；面板和场景标记共用。 */
	UPROPERTY(BlueprintReadOnly, Category = "Slot")
	int32 DisplayIndex = INDEX_NONE;

	/** false 表示该物理入口车道没有显式约束，生成时沿用旧版无约束路由。 */
	UPROPERTY(BlueprintReadOnly, Category = "Slot")
	bool bConfigured = true;

	/** 当前约束的预设；无法由预设表达的组合为 UseTurnMask。 */
	UPROPERTY(BlueprintReadOnly, Category = "Slot")
	FZoneLaneSlotType SlotType = FZoneLaneSlotType::Straight;

	UPROPERTY(BlueprintReadOnly, Category = "Slot", meta = (Bitmask, BitmaskEnum = "/Script/ZoneGraph.EZoneLaneTurnFlags"))
	int32 AllowedTurns = static_cast<int32>(EZoneLaneTurnFlags::Straight);

	UPROPERTY(BlueprintReadOnly, Category = "Slot")
	bool bUseCustomDestination = false;

	/** 现网或候选路径推导出的实际连接方向，不是作者约束。 */
	UPROPERTY(BlueprintReadOnly, Category = "Slot", meta = (Bitmask, BitmaskEnum = "/Script/ZoneGraph.EZoneLaneTurnFlags"))
	int32 ConnectedTurns = 0;

	/** 活动图或候选图中的连接路径数；草稿待重算时为 INDEX_NONE。 */
	UPROPERTY(BlueprintReadOnly, Category = "Slot")
	int32 LaneCount = 0;

	UPROPERTY(BlueprintReadOnly, Category = "Slot")
	bool bCandidateLaneCount = false;
};

/**
 * 一条边 == 多边形的一个点索引 == FZoneLaneData::StartEntryId，
 * 与 FIntersectionData::Sides[] 用的是同一个下标。Lanes 是从该点出发/进站的那组车道。
 */
USTRUCT(BlueprintType)
struct TRAFFICSIM_API FZGVisualizeEdgeEntry
{
	GENERATED_BODY()

	UPROPERTY(BlueprintReadOnly, Category = "Edge")
	int32 EdgeIndex = INDEX_NONE;

	/**
	 * 该边的物理入口车道，按 DisplayIndex 升序。面板按它建行。
	 * 来自 ShapeSnapshots 里对应形状的 SlotTypes[EdgeIndex]，不是 storage。
	 */
	UPROPERTY(BlueprintReadOnly, Category = "Edge")
	TArray<FZGVisualizeSlotEntry> Slots;

	/** 该入口当前使用的 lane profile。面板用它初始化下拉框，切换时按 ID 回查 settings。 */
	UPROPERTY(BlueprintReadOnly, Category = "Edge")
	FGuid CurrentProfileID;

	/** 非空时限定面板下拉框仅展示这批合法车道预设 ID（红框可连接限制下的蓝框配比）。 */
	UPROPERTY(BlueprintReadOnly, Category = "Edge")
	TArray<FGuid> AllowedProfileIDs;

	UPROPERTY(BlueprintReadOnly, Category = "Edge")
	FString CurrentProfileName;

	UPROPERTY(BlueprintReadOnly, Category = "Edge")
	TArray<int32> Lanes;

	/**
	 * 与 Lanes 平行：每条车道的转向（FZoneLaneData::TurnType）。
	 *
	 * 这里刻意不在 RebuildModel() 里填，而是每次 GetZoneEdges() 现从存储读 ——
	 * 转向是可以在面板上直接改的，缓存里的那份随时会过期。
	 */
	UPROPERTY(BlueprintReadOnly, Category = "Edge")
	TArray<FZoneLaneSlotType> LaneTurnTypes;

	/** 该边所有车道首点的平均值：单取一条车道会落在中央分隔带里，取平均更稳。 */
	UPROPERTY(BlueprintReadOnly, Category = "Edge")
	FVector Anchor = FVector::ZeroVector;

	UPROPERTY(BlueprintReadOnly, Category = "Edge")
	FVector Direction = FVector::ForwardVector;
};

/** 单个 Zone 的运行期缓存。只有路口 Zone 才会填充 Edges。 */
USTRUCT()
struct TRAFFICSIM_API FZGVisualizeZoneEntry
{
	GENERATED_BODY()

	int32 ZoneIndex = INDEX_NONE;
	bool bIsIntersection = false;
	FBox Bounds = FBox(ForceInit);
	FVector Center = FVector::ZeroVector;
	TArray<FZGVisualizeEdgeEntry> Edges;
};

UENUM(BlueprintType)
enum class EZGVisualizePickKind : uint8
{
	Intersection	UMETA(DisplayName = "Intersection"),
	Edge			UMETA(DisplayName = "Edge"),
};

/** 路网编辑器当前工具模式 */
UENUM(BlueprintType)
enum class ERoadEditorToolMode : uint8
{
	RoadLane		UMETA(DisplayName = "路网车道"),
	SignalPhase		UMETA(DisplayName = "信号配时"),
};

/** UI 回传给绘制 Actor 的点击意图。 */
USTRUCT(BlueprintType)
struct TRAFFICSIM_API FZGVisualizePick
{
	GENERATED_BODY()

	UPROPERTY(BlueprintReadOnly, Category = "Pick")
	EZGVisualizePickKind Kind = EZGVisualizePickKind::Intersection;

	UPROPERTY(BlueprintReadOnly, Category = "Pick")
	int32 ZoneIndex = INDEX_NONE;

	UPROPERTY(BlueprintReadOnly, Category = "Pick")
	int32 EdgeIndex = INDEX_NONE;
};

/** 点击出口：UI 层只负责把"点了什么"抛给绘制 Actor，选中逻辑由 Actor 决定。 */
DECLARE_MULTICAST_DELEGATE_OneParam(FOnZGVizPick, const FZGVisualizePick&);

/** 车道转向被改了：UI 层只回传"哪条车道改成了什么"，写不写、写到哪由 Actor 决定。 */
/** 行控件 → 面板：某条物理入口车道的转向约束被用户改了。参数：Slot 下标、新约束。 */
DECLARE_MULTICAST_DELEGATE_TwoParams(FOnZGVizLaneTurnTypeChanged, int32 /*SlotIndex*/, FZoneLaneSlotType /*NewType*/);

DECLARE_MULTICAST_DELEGATE_TwoParams(FOnZGVizLaneTurnMaskChanged, int32 /*SlotIndex*/, int32 /*TurnMask*/);

/** 面板 → 绘制 Actor：某条边上的某条物理入口车道被改了。参数：Zone 下标、边（入口点）下标、Slot 下标、新约束。 */
DECLARE_MULTICAST_DELEGATE_FourParams(FOnZGVizSlotTurnTypeChanged, int32 /*ZoneIndex*/, int32 /*EntryIndex*/, int32 /*SlotIndex*/, FZoneLaneSlotType /*NewType*/);

DECLARE_MULTICAST_DELEGATE_FourParams(FOnZGVizSlotTurnMaskChanged, int32 /*ZoneIndex*/, int32 /*EntryIndex*/, int32 /*SlotIndex*/, int32 /*TurnMask*/);

/** 面板 → 绘制 Actor：用户想把某条边所在整段路的 lane profile 换成另一份。参数：Zone 下标、边下标、新 profile 的 ID。 */
DECLARE_MULTICAST_DELEGATE_ThreeParams(FOnZGVizEdgeProfileChanged, int32 /*ZoneIndex*/, int32 /*EdgeIndex*/, FGuid /*ProfileID*/);

/**
 * ULineBatchComponent 的批次布局。
 * 批次号必须 >= 1：0 是 INVALID_ID，ClearBatch(0) 是空操作。
 * 每个 Zone 独占一段连续的批次号，这样单独一条边可以独立清理与重画。
 */
struct TRAFFICSIM_API FZGVisualizeBatchID
{
	/** 所有无法按边寻址的线（非路口 Zone 等）。 */
	static constexpr uint32 Network = 1;

	/** 每 Zone 批次块的起始值。 */
	static constexpr uint32 Base = 16;

	static constexpr uint32 BatchBlockSize = 16384;

	/** 保证 ForZone() + BatchBlockSize 不溢出 uint32。 */
	static constexpr int32 MaxZoneIndex = (1 << 17) - 1;

	/** Zone 块的第 0 个槽放边界，其余每个槽放一条边。 */
	static constexpr int32 MaxEdgeIndex = (int32)BatchBlockSize - 2;

	static FORCEINLINE uint32 ForZone(const int32 ZoneIndex)
	{
		checkSlow(ZoneIndex >= 0 && ZoneIndex <= MaxZoneIndex);
		return Base + uint32(ZoneIndex) * BatchBlockSize;
	}

	static FORCEINLINE uint32 ForEdge(const int32 ZoneIndex, const int32 EdgeIndex)
	{
		checkSlow(EdgeIndex >= 0 && EdgeIndex <= MaxEdgeIndex);
		return ForZone(ZoneIndex) + 1 + uint32(EdgeIndex);
	}
};
