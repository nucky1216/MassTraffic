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
