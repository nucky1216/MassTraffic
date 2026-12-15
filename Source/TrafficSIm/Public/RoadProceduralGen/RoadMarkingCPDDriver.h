#pragma once

#include "CoreMinimal.h"
#include "RoadProceduralGen/RoadProceduralGenTypes.h"

class UPrimitiveComponent;
class UStaticMesh;

/**
 * L2 连续路面标线 CustomPrimitiveData 驱动器。
 * 负责实测检测 SM_Road_AsphaltStrip_1m 的 UV0.y 朝向、计算路段 CPD[0..15] 槽位值，并向 USplineMeshComponent 零动态实例下发。
 */
class TRAFFICSIM_API FRoadMarkingCPDDriver
{
public:
	/**
	 * 检测沥青切片顶面 +Right (Y > 0) 的 UV0.y：
	 * 若 +Right 侧对应 V=1 而非 V=0，则返回 true，使材质自动翻转 V 保证 v=0 严格对齐 Right（Lanes[0]）。
	 */
	static bool DetectAsphaltStripInvertV(const UStaticMesh* AsphaltMesh);

	/** 根据路段拓扑与附加状态计算 CPD[0..15]。 */
	static void ComputeSegmentCPD(
		const FRoadSegmentTopology& Segment,
		int32 SpecialBusLaneBits,
		int32 VariableLaneBits,
		float DraftHighlightAlpha,
		float WaitHeatmapIntensity,
		FRoadMarkingCPDValues& OutCPD);

	/** 将计算好的 CPD[0..15] 与当前 SplineMesh 分块物理弧长写入组件。 */
	static void ApplyToSplineMeshChunk(
		UPrimitiveComponent* TargetComp,
		const FRoadMarkingCPDValues& BaseCPD,
		float ChunkStartArcM,
		float ChunkLengthM);
};
