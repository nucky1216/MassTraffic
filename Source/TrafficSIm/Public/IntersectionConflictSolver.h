#pragma once

#include "CoreMinimal.h"
#include "IntersectionConflictTypes.h"
#include "ZoneGraphTypes.h"

/**
 * P2 路口交叉冲突静态求交、2D OBB (SAT) 碰撞检测与确定性礼让求解器（纯函数、零 UWorld 依赖）
 */
class TRAFFICSIM_API FIntersectionConflictSolver
{
public:
	/** 从 ZoneGraphStorage 离线构建全部路口内部冲突/合流表，并建好 LaneIndex -> ConflictIndices 倒排索引 */
	static int32 BuildConflictTable(
		const FZoneGraphStorage& Storage,
		TArray<FIntersectionConflictPair>& OutConflicts,
		TMap<int32, TArray<int32>>& OutLaneToConflictIndices,
		const TArray<FZoneShapeSnapshot>* OptionalSnapshots = nullptr);

	/** 计算转向路径的静态路权优先级（直行=3 > 右转=2 > 左转=1 > 掉头=0） */
	static int32 ResolveLaneConflictPriority(const FZoneGraphStorage& Storage, int32 LaneIndex);

	/** 2D 面向包围盒分离轴（SAT）重叠检测 */
	static bool Check2DOBBOverlap(
		const FVector& PosA,
		const FVector& DirA,
		float HalfLenA,
		float HalfWidthA,
		const FVector& PosB,
		const FVector& DirB,
		float HalfLenB,
		float HalfWidthB,
		float MarginCm = -10.0f);

	/**
	 * 离线从车辆网格体腰线高度带 (Z ∈ [MinZ+0.24H, MinZ+0.54H]) 提取 2D 凸包并自动剔除后视镜外扩，
	 * 简化为 <= MaxVertices (默认 8) 个顶点的 CCW 贴身轮廓多边形，并应用保凸仿射内缩 InsetCm。
	 */
	static bool BuildWaistSliceConvexHull2D(
		TConstArrayView<FVector> MeshVertices,
		TArray<FVector2D>& OutHullCCW,
		float& OutBoundingRadiusCm,
		int32 MaxVertices = 8,
		float InsetCm = 2.5f);

	/**
	 * 为未离线烘焙凸包的车型或测试实体生成 8 顶点切角八边形贴身轮廓（自动扣除后视镜虚宽与四角圆角倒角）
	 */
	static void BuildFallbackChamferedHull2D(
		float VehicleLengthCm,
		float VehicleWidthCm,
		float CenterOffsetXCm,
		TArray<FVector2D>& OutHullCCW,
		float& OutBoundingRadiusCm);

	/** 计算 2D 凸包相对于本地原点 (0,0) 的最小外接圆半径 (cm) */
	static float ComputeHullBoundingRadius2D(TConstArrayView<FVector2D> LocalHull);

	/**
	 * 2D 凸多边形分离轴（SAT）窄相精确碰撞检测（纯数学、~200ns/对、零 UWorld 依赖）
	 * 输出精确穿透深度、单位法线（A->B）与表面接触点世界坐标。
	 */
	static bool Check2DConvexHullSAT(
		const FVector2D& PosA,
		const FVector2D& FwdA,
		TConstArrayView<FVector2D> LocalHullA,
		const FVector2D& PosB,
		const FVector2D& FwdB,
		TConstArrayView<FVector2D> LocalHullB,
		FVehicleCollisionHit2D& OutHit);

	/**
	 * 三级漏斗连续扫掠 2D 碰撞精判（L1 外接圆粗筛 -> L2 位姿校验 -> L3 2D凸包SAT + 子步二分 TOI）：
	 * 防止高速或 4x 倍速穿透漏判，并将碰撞精准回溯至两车表面恰好接触的 TimeOfImpact ∈ [0, 1]。
	 */
	static bool Check2DConvexHullSweptTOI(
		const FVector& PrevPosA,
		const FVector& PrevDirA,
		const FVector& CurPosA,
		const FVector& CurDirA,
		TConstArrayView<FVector2D> LocalHullA,
		float BoundingRadiusA,
		const FVector& PrevPosB,
		const FVector& PrevDirB,
		const FVector& CurPosB,
		const FVector& CurDirB,
		TConstArrayView<FVector2D> LocalHullB,
		float BoundingRadiusB,
		FVehicleCollisionHit2D& OutHit);

	/** 基于固定种子与实体/冲突对哈希的确定性礼让判决（跨倍速、跨帧严格稳定） */
	static bool ShouldVehicleYieldDeterministic(
		int32 Seed,
		uint64 SerialA,
		uint64 SerialB,
		int32 ConflictId,
		float YieldProbability);

	/** 单个冲突对的车道让行判断（含对称破缺防双车互让与事故防穿模停车） */
	static FIntersectionConflictEvalResult EvaluateSingleConflictYield(const FIntersectionConflictEvalInput& Input);
};
