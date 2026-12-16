#pragma once

#include "CoreMinimal.h"
#include "RoadProceduralGen/RoadProceduralGenTypes.h"
#include "RoadProceduralGen/RoadProceduralStyleDataAsset.h"

class AActor;
class UActorComponent;
class UProceduralMeshComponent;
class USceneComponent;
class USplineMeshComponent;
class UStaticMesh;

struct TRAFFICSIM_API FRoadSegmentBuiltComponents
{
	int32 SnapshotIndex = INDEX_NONE;
	TArray<TObjectPtr<USplineMeshComponent>> AsphaltSplineMeshes;
	TArray<float> ChunkStartArcsM;
	TArray<float> ChunkLengthsM;
	TArray<TObjectPtr<UActorComponent>> AuxiliaryComponents;
};

/**
 * L1 程序化道路路基、高架与路口底板装配器。
 * 严格区分可缩放网格（沥青/箱梁）与固定截面网格（路缘石/人行道/护栏），并使用 2D Ear-Clipping 生成路口中心底板。
 */
class TRAFFICSIM_API FRoadBaseMeshBuilder
{
public:
	/** 自动检测单侧截面（Curb/Sidewalk/Guardrail）在网格局部 Y 的朝向符号（+1 或 -1）。 */
	static float DetectSideProfileOutwardSign(const UStaticMesh* SideProfileMesh);

	/** 构建单条 Spline 路段的 L1 路基组件（沥青切片、双侧缘石/人行道/缓坡、或高架箱梁/护栏/防眩墙/分流鼻/钢桁架桥/桥墩）。 */
	static void BuildSegmentBase(
		AActor* Owner,
		USceneComponent* RootComp,
		const FRoadSegmentTopology& Segment,
		const URoadProceduralStyleDataAsset* Style,
		const FRoadMarkingCPDValues& BaseCPD,
		FRoadSegmentBuiltComponents& OutBuiltSegment,
		TArray<TObjectPtr<UActorComponent>>& InOutAllGeneratedComponents,
		FRoadBaseMeshStats& InOutBaseStats,
		bool bForceBridgeTruss = false);

	/** 使用 2D Ear-Clipping 三角剖分构建路口 Polygon 纯平底板及转角圆弧路缘石。 */
	static UProceduralMeshComponent* BuildIntersectionDeck(
		AActor* Owner,
		USceneComponent* RootComp,
		const FIntersectionPolygonTopology& Intersection,
		const URoadProceduralStyleDataAsset* Style,
		TArray<TObjectPtr<UActorComponent>>& InOutAllGeneratedComponents);

	/** 构建 2 点渠化过渡段无缝沥青底板（含 S 型斜向平滑渐变双黄线）及两侧连续路缘石/人行道。 */
	static UProceduralMeshComponent* BuildTransitionDeck(
		AActor* Owner,
		USceneComponent* RootComp,
		const FRoadTransitionTopology& Transition,
		const URoadProceduralStyleDataAsset* Style,
		TArray<TObjectPtr<UActorComponent>>& InOutAllGeneratedComponents);
};
