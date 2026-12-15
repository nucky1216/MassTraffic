#pragma once

#include "CoreMinimal.h"
#include "RoadProceduralGen/RoadProceduralGenTypes.h"
#include "RoadProceduralGen/RoadProceduralStyleDataAsset.h"

class AActor;
class UActorComponent;
class UInstancedStaticMeshComponent;
class USceneComponent;
class UStaticMesh;

struct TRAFFICSIM_API FRoadsideDistrictISMSet
{
	TMap<TObjectPtr<UStaticMesh>, TObjectPtr<UInstancedStaticMeshComponent>> MeshToISM;

	void ClearAllInstances();
	void ResetPointers();
};

struct TRAFFICSIM_API FRoadsideDistrictBuildConfig
{
	int32 DistrictSeed = 202601;
	EProceduralDistrictTheme DistrictTheme = EProceduralDistrictTheme::Mixed;
	int32 MaxBuildingFloors = 2;
	const TMap<FIntPoint, EProceduralLotOverrideKind>* LotOverrides = nullptr;
	bool bEnableBuildings = true;
	bool bEnableStreetFurniture = true;
};

/**
 * L4 沿路建筑与街景装配器：
 * 1. 基于「关卡 DistrictSeed + 1m 量化空间哈希 LotSeed + 地标 LotOverrides」三层确定性架构生成住宅/商业/工业/公共建筑与口袋公园；
 * 2. 严格检测 FRoadExclusionBox、FRoadSightlineKeepOutZone 与已占地块边界，零压路、零挡灯；
 * 3. 所有组件按 StaticMesh 动态池化为 UInstancedStaticMeshComponent（带 RF_Transient），编辑车道配比时零换脸。
 */
class TRAFFICSIM_API FRoadsideDistrictAssembler
{
public:
	static void RebuildDistrict(
		AActor* Owner,
		USceneComponent* RootComp,
		TConstArrayView<FRoadSegmentTopology> Segments,
		TConstArrayView<FIntersectionPolygonTopology> Intersections,
		const URoadProceduralStyleDataAsset* Style,
		const TMap<int32, FRoadSegmentSpecialMasks>& SpecialMasksBySplineSnap,
		TConstArrayView<FRoadExclusionBox> ExclusionBoxes,
		TConstArrayView<FRoadSightlineKeepOutZone> SightlineZones,
		const FRoadsideDistrictBuildConfig& Config,
		FRoadsideDistrictISMSet& InOutSet,
		TArray<TObjectPtr<UActorComponent>>& InOutAllGeneratedComponents,
		FRoadsideDistrictStats& OutStats,
		TArray<FIntPoint>* OutGeneratedLotKeys = nullptr);
};
