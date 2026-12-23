// Copyright Epic Games, Inc. All Rights Reserved.

#include "TrafficODRoutingTable.h"
#include "HAL/IConsoleManager.h"
#include "Math/RandomStream.h"
#include "ProfilingDebugging/CpuProfilerTrace.h"
#include "RoadChannelizationSplitter.h"
#include "TrafficStagingTypes.h"
#include "TrafficTypes.h"
#include "ZoneGraphQuery.h"

namespace
{
	static TAutoConsoleVariable<int32> CVarTrafficSimODEnableScheduledDemand(
		TEXT("TrafficSim.OD.EnableScheduledDemand"),
		1,
		TEXT("是否启用有限确定性 OD 波次发车与目标出口寻路 (1=启用, 0=回退无限沙盒发车)"),
		ECVF_Default);

	static TAutoConsoleVariable<int32> CVarTrafficSimODDebugDrawGatesAndRoutes(
		TEXT("TrafficSim.OD.DebugDrawGatesAndRoutes"),
		0,
		TEXT("是否在视口绘制红框外部出入口锚点与车辆目标出口调试连线 (1=开启, 0=关闭)"),
		ECVF_Default);

	static TAutoConsoleVariable<float> CVarTrafficStagingPreplaceStopLineKeepOutCm(
		TEXT("TrafficSim.StagingDock.PreplaceStopLineKeepOutCm"),
		220.0f,
		TEXT("入口路段预置早高峰车阵距路口停止线末端保留的安全缓冲距离(cm，默认220cm约2.2m，其余全路段填满)"),
		ECVF_Default);

	static TAutoConsoleVariable<int32> CVarTrafficSimLaneChangeEnable(
		TEXT("TrafficSim.LaneChange.Enable"),
		1,
		TEXT("是否启用基于车道级导航表的分区自主变道系统 (1=启用, 0=关闭回退纯沿道模式)"),
		ECVF_Default);

	static TAutoConsoleVariable<float> CVarTrafficSimLaneChangeSolidApproachLengthCm(
		TEXT("TrafficSim.LaneChange.SolidApproachLengthCm"),
		2000.0f,
		TEXT("停止线前白色实线禁止普通车变道区域长度(cm，默认2000cm=20m，与程序化路面SDF标线SolidApproachLengthM严格对齐)"),
		ECVF_Default);

	static TAutoConsoleVariable<float> CVarTrafficSimLaneChangeStopLineSetbackCm(
		TEXT("TrafficSim.LaneChange.StopLineSetbackCm"),
		350.0f,
		TEXT("停止线距路口ZoneGraph车道末端的退让距离(cm，默认350cm=3.5m，与程序化路面StopLineSetbackCm对齐)"),
		ECVF_Default);

	static TAutoConsoleVariable<float> CVarTrafficSimLaneChangeMinDistPerShiftCm(
		TEXT("TrafficSim.LaneChange.MinDistPerShiftCm"),
		260.0f,
		TEXT("单次自主变道在虚线区末端前所需的最小纵向安全缓冲距离(cm，默认260cm，多跨道按次数线性叠加)"),
		ECVF_Default);

	static TAutoConsoleVariable<float> CVarTrafficSimLaneChangeAggressiveKeepOutCm(
		TEXT("TrafficSim.LaneChange.AggressiveKeepOutCm"),
		550.0f,
		TEXT("爱加塞个性车(AggressiveCutter)允许突破实线强行加塞的最小距路口末端禁区(cm，默认550cm约停止线前2m)"),
		ECVF_Default);

	struct FPeripheralLaneEndpoint
	{
		int32 LaneIndex = INDEX_NONE;
		int32 ZoneIndex = INDEX_NONE;
		bool bIsEntry = false;
		FVector EndpointLocation = FVector::ZeroVector;
	};

	struct FGateEndpointCluster
	{
		int32 PrimaryZoneIndex = INDEX_NONE;
		FVector SumLocation = FVector::ZeroVector;
		int32 PointCount = 0;
		TArray<FPeripheralLaneEndpoint> Endpoints;

		FVector GetCentroid() const
		{
			return (PointCount > 0) ? (SumLocation / static_cast<double>(PointCount)) : FVector::ZeroVector;
		}
	};

	// 12 色高区分度终点辨识色调色板（适配单十字路口到 3x3 组合街区）
	const FLinearColor DefaultGatePalette[12] = {
		FLinearColor(0.12f, 0.52f, 0.92f, 1.0f), // A - 智慧湖蓝
		FLinearColor(0.08f, 0.66f, 0.38f, 1.0f), // B - 翡翠通行绿
		FLinearColor(0.96f, 0.62f, 0.14f, 1.0f), // C - 暖琥珀橙
		FLinearColor(0.86f, 0.26f, 0.34f, 1.0f), // D - 珊瑚红
		FLinearColor(0.58f, 0.34f, 0.92f, 1.0f), // E - 霓虹紫罗兰
		FLinearColor(0.06f, 0.72f, 0.76f, 1.0f), // F - 青碧青
		FLinearColor(0.92f, 0.34f, 0.68f, 1.0f), // G - 玫红
		FLinearColor(0.56f, 0.78f, 0.14f, 1.0f), // H - 柠绿
		FLinearColor(0.96f, 0.44f, 0.12f, 1.0f), // I - 橘红
		FLinearColor(0.24f, 0.42f, 0.96f, 1.0f), // J - 钴蓝
		FLinearColor(0.18f, 0.78f, 0.56f, 1.0f), // K - 薄荷绿
		FLinearColor(0.82f, 0.58f, 0.24f, 1.0f)  // L - 焦糖金
	};

	void CollectPeripheralEndpoints(
		const FZoneGraphStorage& Storage,
		const TBitArray<>& IsIntersectionZone,
		const TBitArray<>& IsTransitionZone,
		TArray<FPeripheralLaneEndpoint>& OutEndpoints)
	{
		OutEndpoints.Reset();

		for (int32 LaneIdx = 0; LaneIdx < Storage.Lanes.Num(); ++LaneIdx)
		{
			const FZoneLaneData& Lane = Storage.Lanes[LaneIdx];
			if (!Storage.Zones.IsValidIndex(Lane.ZoneIndex))
			{
				continue;
			}
			if (IsIntersectionZone[Lane.ZoneIndex] || IsTransitionZone[Lane.ZoneIndex])
			{
				continue;
			}
			if (Lane.PointsBegin < 0 || Lane.PointsEnd <= Lane.PointsBegin || Lane.PointsEnd > Storage.LanePoints.Num())
			{
				continue;
			}

			bool bHasIncoming = false;
			bool bHasOutgoing = false;
			for (int32 LinkIdx = Lane.LinksBegin; LinkIdx < Lane.LinksEnd; ++LinkIdx)
			{
				if (!Storage.LaneLinks.IsValidIndex(LinkIdx))
				{
					continue;
				}
				const FZoneLaneLinkData& Link = Storage.LaneLinks[LinkIdx];
				if (Link.Type == EZoneLaneLinkType::Incoming)
				{
					bHasIncoming = true;
				}
				else if (Link.Type == EZoneLaneLinkType::Outgoing)
				{
					bHasOutgoing = true;
				}
			}

			if (!bHasIncoming)
			{
				FPeripheralLaneEndpoint EntryEp;
				EntryEp.LaneIndex = LaneIdx;
				EntryEp.ZoneIndex = Lane.ZoneIndex;
				EntryEp.bIsEntry = true;
				EntryEp.EndpointLocation = Storage.LanePoints[Lane.PointsBegin];
				OutEndpoints.Add(EntryEp);
			}

			if (!bHasOutgoing)
			{
				FPeripheralLaneEndpoint ExitEp;
				ExitEp.LaneIndex = LaneIdx;
				ExitEp.ZoneIndex = Lane.ZoneIndex;
				ExitEp.bIsEntry = false;
				ExitEp.EndpointLocation = Storage.LanePoints[Lane.PointsEnd - 1];
				OutEndpoints.Add(ExitEp);
			}
		}
	}

	int32 PickDeterministicVehicleType(
		TConstArrayView<float> VehicleTypeWeights,
		const int32 Seed,
		const int32 WaveIndex,
		const int32 IndexInWave)
	{
		if (VehicleTypeWeights.IsEmpty())
		{
			return 0;
		}

		double TotalWeight = 0.0;
		for (const float Weight : VehicleTypeWeights)
		{
			TotalWeight += FMath::Max(0.0, static_cast<double>(Weight));
		}

		if (TotalWeight <= KINDA_SMALL_NUMBER)
		{
			const uint32 MixedHash = HashCombine(
				HashCombine(static_cast<uint32>(Seed), static_cast<uint32>(WaveIndex * 73856093)),
				static_cast<uint32>(IndexInWave * 19349663));
			return static_cast<int32>(MixedHash % static_cast<uint32>(VehicleTypeWeights.Num()));
		}

		const int32 ItemSeed = static_cast<int32>(HashCombine(
			HashCombine(static_cast<uint32>(Seed), static_cast<uint32>((WaveIndex + 1) * 73856093)),
			static_cast<uint32>((IndexInWave + 1) * 19349663)));
		FRandomStream Stream(ItemSeed);
		const double Target = Stream.FRandRange(0.0f, 1.0f) * TotalWeight;

		double Running = 0.0;
		for (int32 TypeIdx = 0; TypeIdx < VehicleTypeWeights.Num(); ++TypeIdx)
		{
			Running += FMath::Max(0.0, static_cast<double>(VehicleTypeWeights[TypeIdx]));
			if (Target <= Running)
			{
				return TypeIdx;
			}
		}
		return VehicleTypeWeights.Num() - 1;
	}
}

bool FTrafficODRoutingTable::IsScheduledDemandEnabled()
{
	return CVarTrafficSimODEnableScheduledDemand.GetValueOnAnyThread() != 0;
}

bool FTrafficODRoutingTable::IsDebugDrawGatesAndRoutesEnabled()
{
	return CVarTrafficSimODDebugDrawGatesAndRoutes.GetValueOnAnyThread() != 0;
}

bool FTrafficODRoutingTable::IsAutonomousLaneChangeEnabled()
{
	return CVarTrafficSimLaneChangeEnable.GetValueOnAnyThread() != 0;
}

float FTrafficODRoutingTable::GetSolidApproachLineLengthCm()
{
	return FMath::Max(0.0f, CVarTrafficSimLaneChangeSolidApproachLengthCm.GetValueOnAnyThread());
}

float FTrafficODRoutingTable::GetStopLineSetbackCm()
{
	return FMath::Max(0.0f, CVarTrafficSimLaneChangeStopLineSetbackCm.GetValueOnAnyThread());
}

float FTrafficODRoutingTable::GetMinDistPerLaneChangeCm()
{
	return FMath::Max(50.0f, CVarTrafficSimLaneChangeMinDistPerShiftCm.GetValueOnAnyThread());
}

float FTrafficODRoutingTable::GetAggressiveCutterKeepOutCm()
{
	return FMath::Max(150.0f, CVarTrafficSimLaneChangeAggressiveKeepOutCm.GetValueOnAnyThread());
}

FString FTrafficODRoutingTable::MakeDefaultGateShortCode(const int32 GateIndex)
{
	const int32 SafeIdx = FMath::Max(0, GateIndex);
	if (SafeIdx < 26)
	{
		TCHAR Ch = static_cast<TCHAR>(TEXT('A') + SafeIdx);
		return FString(1, &Ch);
	}
	return FString::Printf(TEXT("G%d"), SafeIdx - 25);
}

FLinearColor FTrafficODRoutingTable::GetDefaultGatePaletteColor(const int32 GateIndex)
{
	return DefaultGatePalette[FMath::Abs(GateIndex) % UE_ARRAY_COUNT(DefaultGatePalette)];
}

void FTrafficODRoutingTable::Reset()
{
	bIsBuilt = false;
	CachedLaneCount = 0;
	ResolvedGates.Reset();
	GateIdToIndex.Reset();
	LaneToEntryGateIndex.Reset();
	LaneToExitGateIndex.Reset();
	LaneIsIntersectionBits.Empty();
	LaneIsTransitionBits.Empty();
	LaneLeftAdjacent.Reset();
	LaneRightAdjacent.Reset();
	LaneLengthCache.Reset();
	LaneDistToNextIntersectionFromEnd.Reset();
	MinHopsFlat.Reset();
	NextIntersectionTurnMaskFlat.Reset();
	MinLaneChangesFlat.Reset();
	RecommendedShiftDirFlat.Reset();
}

const FTrafficResolvedGateBinding* FTrafficODRoutingTable::GetResolvedGate(const int32 GateIndex) const
{
	return ResolvedGates.IsValidIndex(GateIndex) ? &ResolvedGates[GateIndex] : nullptr;
}

int32 FTrafficODRoutingTable::FindGateIndexById(const FName GateId) const
{
	if (GateId == NAME_None)
	{
		return INDEX_NONE;
	}
	const int32* Found = GateIdToIndex.Find(GateId);
	return Found ? *Found : INDEX_NONE;
}

void FTrafficODRoutingTable::IdentifyIntersectionAndTransitionZones(
	const FZoneGraphStorage& Storage,
	const TConstArrayView<FZoneShapeSnapshot> OptionalSnapshots,
	const FZoneGraphTag OptionalConnectorTag,
	const FZoneGraphTagFilter* OptionalIntersectionFilter,
	TBitArray<>& OutIsIntersectionZone,
	TBitArray<>& OutIsTransitionZone)
{
	const int32 NumZones = Storage.Zones.Num();
	OutIsIntersectionZone.Init(false, NumZones);
	OutIsTransitionZone.Init(false, NumZones);

	const FZoneGraphTag TransitionTag = FRoadChannelizationSplitter::FindTagByName(TEXT("RoadTransition"));
	const FZoneGraphTag IntersectionTag = FRoadChannelizationSplitter::FindTagByName(TEXT("Intersection"));
	const bool bHasCustomFilter = OptionalIntersectionFilter != nullptr
		&& (OptionalIntersectionFilter->AnyTags != FZoneGraphTagMask::None
			|| OptionalIntersectionFilter->AllTags != FZoneGraphTagMask::None
			|| OptionalIntersectionFilter->NotTags != FZoneGraphTagMask::None);

	TMap<int32, const FZoneShapeSnapshot*> ZoneToSnapshot;
	ZoneToSnapshot.Reserve(OptionalSnapshots.Num());
	for (int32 SnapIdx = 0; SnapIdx < OptionalSnapshots.Num(); ++SnapIdx)
	{
		const FZoneShapeSnapshot& Snap = OptionalSnapshots[SnapIdx];
		const int32 MappedZoneIdx = (Snap.ZoneIndex != INDEX_NONE) ? Snap.ZoneIndex : SnapIdx;
		if (Storage.Zones.IsValidIndex(MappedZoneIdx))
		{
			ZoneToSnapshot.Add(MappedZoneIdx, &Snap);
		}
	}

	for (int32 ZoneIdx = 0; ZoneIdx < NumZones; ++ZoneIdx)
	{
		const FZoneData& ZoneData = Storage.Zones[ZoneIdx];
		const FZoneShapeSnapshot* const* SnapPtr = ZoneToSnapshot.Find(ZoneIdx);
		const FZoneShapeSnapshot* Snap = SnapPtr ? *SnapPtr : nullptr;

		// 1. 优先识别红框/蓝框 2 点过渡 Polygon（绝不能被误判为路口或外围红框）
		const bool bIsTransitionBySnap = (Snap != nullptr) && Snap->IsTransitionPolygon();
		const bool bIsTransitionByTag = TransitionTag.IsValid() && ZoneData.Tags.Contains(TransitionTag);
		if (bIsTransitionBySnap || bIsTransitionByTag)
		{
			OutIsTransitionZone[ZoneIdx] = true;
			continue;
		}

		// 2. 识别路口多边形 Zone
		if ((OptionalConnectorTag.IsValid() && ZoneData.Tags.Contains(OptionalConnectorTag))
			|| (IntersectionTag.IsValid() && ZoneData.Tags.Contains(IntersectionTag))
			|| (bHasCustomFilter && OptionalIntersectionFilter->Pass(ZoneData.Tags)))
		{
			OutIsIntersectionZone[ZoneIdx] = true;
			continue;
		}

		if (Snap != nullptr)
		{
			if (Snap->ShapeType == FZoneShapeType::Polygon)
			{
				OutIsIntersectionZone[ZoneIdx] = true;
			}
			continue;
		}

		// 3. 无快照且无 Tag 兜底：>=3 个不同 StartEntryId 的 Zone 视为路口
		TSet<uint16> DistinctEntries;
		for (int32 LaneIdx = ZoneData.LanesBegin; LaneIdx < ZoneData.LanesEnd; ++LaneIdx)
		{
			if (Storage.Lanes.IsValidIndex(LaneIdx))
			{
				DistinctEntries.Add(Storage.Lanes[LaneIdx].StartEntryId);
				if (DistinctEntries.Num() >= 3)
				{
					OutIsIntersectionZone[ZoneIdx] = true;
					break;
				}
			}
		}
	}
}

void FTrafficODRoutingTable::AutoDiscoverDefaultGates(
	const FZoneGraphStorage& Storage,
	const TConstArrayView<FZoneShapeSnapshot> OptionalSnapshots,
	TArray<FTrafficGateDefinition>& OutGates,
	const FZoneGraphTag OptionalConnectorTag,
	const FZoneGraphTagFilter* OptionalIntersectionFilter,
	const float EndpointClusterRadiusCm)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(FTrafficODRoutingTable_AutoDiscoverDefaultGates);
	OutGates.Reset();
	if (Storage.Lanes.IsEmpty() || Storage.Zones.IsEmpty())
	{
		return;
	}

	TBitArray<> IsIntersectionZone;
	TBitArray<> IsTransitionZone;
	IdentifyIntersectionAndTransitionZones(
		Storage, OptionalSnapshots, OptionalConnectorTag, OptionalIntersectionFilter,
		IsIntersectionZone, IsTransitionZone);

	TArray<FPeripheralLaneEndpoint> Endpoints;
	CollectPeripheralEndpoints(Storage, IsIntersectionZone, IsTransitionZone, Endpoints);
	if (Endpoints.IsEmpty())
	{
		return;
	}

	const float ClusterRadiusSq = FMath::Square(FMath::Max(200.0f, EndpointClusterRadiusCm));
	TArray<FGateEndpointCluster> Clusters;

	for (const FPeripheralLaneEndpoint& Ep : Endpoints)
	{
		int32 BestClusterIdx = INDEX_NONE;
		double BestDistSq = ClusterRadiusSq;

		for (int32 ClusterIdx = 0; ClusterIdx < Clusters.Num(); ++ClusterIdx)
		{
			const FGateEndpointCluster& Cluster = Clusters[ClusterIdx];
			if (Cluster.PrimaryZoneIndex != Ep.ZoneIndex)
			{
				continue;
			}
			const double DistSq = FVector::DistSquared2D(Cluster.GetCentroid(), Ep.EndpointLocation);
			if (DistSq <= BestDistSq)
			{
				BestDistSq = DistSq;
				BestClusterIdx = ClusterIdx;
			}
		}

		if (BestClusterIdx == INDEX_NONE)
		{
			FGateEndpointCluster NewCluster;
			NewCluster.PrimaryZoneIndex = Ep.ZoneIndex;
			NewCluster.SumLocation = Ep.EndpointLocation;
			NewCluster.PointCount = 1;
			NewCluster.Endpoints.Add(Ep);
			Clusters.Add(MoveTemp(NewCluster));
		}
		else
		{
			FGateEndpointCluster& Cluster = Clusters[BestClusterIdx];
			Cluster.SumLocation += Ep.EndpointLocation;
			++Cluster.PointCount;
			Cluster.Endpoints.Add(Ep);
		}
	}

	FVector NetworkCenter = FVector::ZeroVector;
	for (const FGateEndpointCluster& Cluster : Clusters)
	{
		NetworkCenter += Cluster.GetCentroid();
	}
	if (!Clusters.IsEmpty())
	{
		NetworkCenter /= static_cast<double>(Clusters.Num());
	}

	// 按围绕路网中心的方位角排序，确保自动命名稳定
	Clusters.Sort([&NetworkCenter](const FGateEndpointCluster& A, const FGateEndpointCluster& B)
	{
		const FVector DeltaA = A.GetCentroid() - NetworkCenter;
		const FVector DeltaB = B.GetCentroid() - NetworkCenter;
		const double AngleA = FMath::Atan2(DeltaA.Y, DeltaA.X);
		const double AngleB = FMath::Atan2(DeltaB.Y, DeltaB.X);
		if (!FMath::IsNearlyEqual(AngleA, AngleB, 1e-4))
		{
			return AngleA < AngleB;
		}
		return A.PrimaryZoneIndex < B.PrimaryZoneIndex;
	});

	TMap<FName, int32> DirectionCounter;
	for (int32 ClusterIdx = 0; ClusterIdx < Clusters.Num(); ++ClusterIdx)
	{
		const FVector Centroid = Clusters[ClusterIdx].GetCentroid();
		const FVector Offset = Centroid - NetworkCenter;

		FName BaseId = NAME_None;
		FString BaseCnName;
		int32 PaletteIdx = ClusterIdx % 4;
		if (FMath::Abs(Offset.X) >= FMath::Abs(Offset.Y))
		{
			if (Offset.X >= 0.0)
			{
				BaseId = FName(TEXT("East"));
				BaseCnName = TEXT("东侧出入口");
				PaletteIdx = 0;
			}
			else
			{
				BaseId = FName(TEXT("West"));
				BaseCnName = TEXT("西侧出入口");
				PaletteIdx = 2;
			}
		}
		else
		{
			if (Offset.Y >= 0.0)
			{
				BaseId = FName(TEXT("South"));
				BaseCnName = TEXT("南侧出入口");
				PaletteIdx = 1;
			}
			else
			{
				BaseId = FName(TEXT("North"));
				BaseCnName = TEXT("北侧出入口");
				PaletteIdx = 3;
			}
		}

		int32& Count = DirectionCounter.FindOrAdd(BaseId);
		++Count;

		FTrafficGateDefinition Def;
		Def.GateId = (Count == 1) ? BaseId : FName(*FString::Printf(TEXT("%s_%d"), *BaseId.ToString(), Count));
		Def.ShortCode = MakeDefaultGateShortCode(ClusterIdx);
		Def.DisplayName = (Count == 1)
			? FText::FromString(BaseCnName)
			: FText::FromString(FString::Printf(TEXT("%s #%d"), *BaseCnName, Count));
		Def.AccentColor = GetDefaultGatePaletteColor(ClusterIdx);
		Def.WorldAnchorLocation = Centroid;
		Def.AnchorMatchRadiusCm = FMath::Max(200.0f, EndpointClusterRadiusCm);
		OutGates.Add(MoveTemp(Def));
	}
}

bool FTrafficODRoutingTable::Rebuild(
	const FZoneGraphStorage& Storage,
	const TConstArrayView<FTrafficGateDefinition> InGates,
	const TConstArrayView<FZoneShapeSnapshot> OptionalSnapshots,
	const FZoneGraphTag OptionalConnectorTag,
	const FZoneGraphTagFilter* OptionalIntersectionFilter,
	FString* OutError)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(FTrafficODRoutingTable_Rebuild);
	Reset();

	if (Storage.Lanes.IsEmpty() || Storage.Zones.IsEmpty())
	{
		if (OutError)
		{
			*OutError = TEXT("ZoneGraphStorage 为空，无法构建 OD 反向可达表。");
		}
		return false;
	}

	TArray<FTrafficGateDefinition> EffectiveGates;
	if (!InGates.IsEmpty())
	{
		EffectiveGates.Append(InGates.GetData(), InGates.Num());
	}
	else
	{
		AutoDiscoverDefaultGates(
			Storage, OptionalSnapshots, EffectiveGates,
			OptionalConnectorTag, OptionalIntersectionFilter);
	}

	if (EffectiveGates.IsEmpty())
	{
		if (OutError)
		{
			*OutError = TEXT("未找到任何外部红框出入口定义，无法构建 OD 反向可达表。");
		}
		return false;
	}

	// 1. 识别路口 Zone 与过渡段 Zone
	TBitArray<> IsIntersectionZone;
	TBitArray<> IsTransitionZone;
	IdentifyIntersectionAndTransitionZones(
		Storage, OptionalSnapshots, OptionalConnectorTag, OptionalIntersectionFilter,
		IsIntersectionZone, IsTransitionZone);

	CachedLaneCount = Storage.Lanes.Num();
	LaneIsIntersectionBits.Init(false, CachedLaneCount);
	LaneIsTransitionBits.Init(false, CachedLaneCount);
	LaneLeftAdjacent.Init(INDEX_NONE, CachedLaneCount);
	LaneRightAdjacent.Init(INDEX_NONE, CachedLaneCount);
	LaneLengthCache.Init(0.0f, CachedLaneCount);
	LaneDistToNextIntersectionFromEnd.Init(FLT_MAX, CachedLaneCount);

	for (int32 LaneIdx = 0; LaneIdx < CachedLaneCount; ++LaneIdx)
	{
		const FZoneLaneData& Lane = Storage.Lanes[LaneIdx];
		const int32 ZoneIdx = Lane.ZoneIndex;
		if (Storage.Zones.IsValidIndex(ZoneIdx))
		{
			if (IsIntersectionZone[ZoneIdx])
			{
				LaneIsIntersectionBits[LaneIdx] = true;
			}
			else if (IsTransitionZone[ZoneIdx])
			{
				LaneIsTransitionBits[LaneIdx] = true;
			}
		}

		float LenCm = 0.0f;
		UE::ZoneGraph::Query::GetLaneLength(Storage, static_cast<uint32>(LaneIdx), LenCm);
		LaneLengthCache[LaneIdx] = FMath::Max(0.0f, LenCm);
	}

	// 1B. 提取普通路段车道的同向左右相邻车道（排除逆向 OppositeDirection、路口与过渡段）
	for (int32 LaneIdx = 0; LaneIdx < CachedLaneCount; ++LaneIdx)
	{
		if (LaneIsIntersectionBits[LaneIdx] || LaneIsTransitionBits[LaneIdx])
		{
			continue;
		}
		const FZoneLaneData& Lane = Storage.Lanes[LaneIdx];
		for (int32 LinkIdx = Lane.LinksBegin; LinkIdx < Lane.LinksEnd; ++LinkIdx)
		{
			if (!Storage.LaneLinks.IsValidIndex(LinkIdx))
			{
				continue;
			}
			const FZoneLaneLinkData& Link = Storage.LaneLinks[LinkIdx];
			if (Link.Type != EZoneLaneLinkType::Adjacent
				|| Link.HasFlags(EZoneLaneLinkFlags::OppositeDirection)
				|| !Storage.Lanes.IsValidIndex(Link.DestLaneIndex)
				|| Link.DestLaneIndex == LaneIdx)
			{
				continue;
			}
			const int32 DestIdx = Link.DestLaneIndex;
			if (LaneIsIntersectionBits[DestIdx] || LaneIsTransitionBits[DestIdx])
			{
				continue;
			}
			if (Storage.Lanes[DestIdx].ZoneIndex != Lane.ZoneIndex)
			{
				continue;
			}

			if (Link.HasFlags(EZoneLaneLinkFlags::Left) && LaneLeftAdjacent[LaneIdx] == INDEX_NONE)
			{
				LaneLeftAdjacent[LaneIdx] = DestIdx;
			}
			else if (Link.HasFlags(EZoneLaneLinkFlags::Right) && LaneRightAdjacent[LaneIdx] == INDEX_NONE)
			{
				LaneRightAdjacent[LaneIdx] = DestIdx;
			}
		}
	}

	// 2. 注册去重后的 Gate 列表
	ResolvedGates.Reserve(EffectiveGates.Num());
	for (const FTrafficGateDefinition& Def : EffectiveGates)
	{
		if (Def.GateId == NAME_None)
		{
			if (OutError)
			{
				*OutError = TEXT("存在空的 GateId 定义。");
			}
			Reset();
			return false;
		}
		if (GateIdToIndex.Contains(Def.GateId))
		{
			if (OutError)
			{
				*OutError = FString::Printf(TEXT("存在重复的 GateId 定义：%s"), *Def.GateId.ToString());
			}
			Reset();
			return false;
		}

		const int32 NewIndex = ResolvedGates.Num();
		GateIdToIndex.Add(Def.GateId, NewIndex);

		FTrafficResolvedGateBinding Binding;
		Binding.GateId = Def.GateId;
		Binding.ShortCode = Def.ShortCode.IsEmpty() ? MakeDefaultGateShortCode(NewIndex) : Def.ShortCode;
		Binding.DisplayName = Def.DisplayName.IsEmpty() ? FText::FromName(Def.GateId) : Def.DisplayName;
		Binding.AccentColor = Def.AccentColor;
		Binding.ResolvedAnchorLocation = Def.WorldAnchorLocation;
		Binding.SupplementFlow = Def.SupplementFlow;
		ResolvedGates.Add(MoveTemp(Binding));
	}

	// 3. 收集全部外围红框端点，按 Voronoi 最近邻绑定至各自 Gate（避免重叠半径导致双绑）
	TArray<FPeripheralLaneEndpoint> PeripheralEndpoints;
	CollectPeripheralEndpoints(Storage, IsIntersectionZone, IsTransitionZone, PeripheralEndpoints);

	LaneToEntryGateIndex.Init(INDEX_NONE, CachedLaneCount);
	LaneToExitGateIndex.Init(INDEX_NONE, CachedLaneCount);

	TArray<FVector> GateCentroidSums;
	TArray<int32> GateCentroidCounts;
	GateCentroidSums.Init(FVector::ZeroVector, ResolvedGates.Num());
	GateCentroidCounts.Init(0, ResolvedGates.Num());

	for (const FPeripheralLaneEndpoint& Ep : PeripheralEndpoints)
	{
		int32 BestGateIdx = INDEX_NONE;
		double BestDistSq = TNumericLimits<double>::Max();

		for (int32 GateIdx = 0; GateIdx < EffectiveGates.Num(); ++GateIdx)
		{
			const float Radius = FMath::Max(200.0f, EffectiveGates[GateIdx].AnchorMatchRadiusCm);
			const double RadiusSq = FMath::Square(static_cast<double>(Radius));
			const double DistSq = FVector::DistSquared2D(EffectiveGates[GateIdx].WorldAnchorLocation, Ep.EndpointLocation);
			if (DistSq <= RadiusSq && DistSq < BestDistSq)
			{
				BestDistSq = DistSq;
				BestGateIdx = GateIdx;
			}
		}

		if (BestGateIdx == INDEX_NONE)
		{
			continue;
		}

		FTrafficResolvedGateBinding& Binding = ResolvedGates[BestGateIdx];
		if (Binding.FixedTrunkZoneIndex == INDEX_NONE)
		{
			Binding.FixedTrunkZoneIndex = Ep.ZoneIndex;
		}

		if (Ep.bIsEntry)
		{
			Binding.EntryLaneIndices.Add(Ep.LaneIndex);
			LaneToEntryGateIndex[Ep.LaneIndex] = BestGateIdx;
		}
		else
		{
			Binding.ExitLaneIndices.Add(Ep.LaneIndex);
			LaneToExitGateIndex[Ep.LaneIndex] = BestGateIdx;
		}

		GateCentroidSums[BestGateIdx] += Ep.EndpointLocation;
		++GateCentroidCounts[BestGateIdx];
	}

	for (int32 GateIdx = 0; GateIdx < ResolvedGates.Num(); ++GateIdx)
	{
		FTrafficResolvedGateBinding& Binding = ResolvedGates[GateIdx];
		Binding.EntryLaneIndices.Sort();
		Binding.ExitLaneIndices.Sort();
		if (GateCentroidCounts[GateIdx] > 0)
		{
			Binding.ResolvedAnchorLocation = GateCentroidSums[GateIdx] / static_cast<double>(GateCentroidCounts[GateIdx]);
		}

		// 计算该 Gate 的驶入方向（优先取入口车道起点切线均值；纯出口单行道则取出口终点切线反方向）
		FVector SumInwardDir = FVector::ZeroVector;
		for (const int32 EntryLaneIdx : Binding.EntryLaneIndices)
		{
			const FZoneLaneData& Lane = Storage.Lanes[EntryLaneIdx];
			if (Lane.PointsEnd - Lane.PointsBegin >= 2)
			{
				const FVector Dir = (Storage.LanePoints[Lane.PointsBegin + 1] - Storage.LanePoints[Lane.PointsBegin]).GetSafeNormal2D();
				if (!Dir.IsNearlyZero())
				{
					SumInwardDir += Dir;
				}
			}
		}
		if (SumInwardDir.IsNearlyZero())
		{
			for (const int32 ExitLaneIdx : Binding.ExitLaneIndices)
			{
				const FZoneLaneData& Lane = Storage.Lanes[ExitLaneIdx];
				if (Lane.PointsEnd - Lane.PointsBegin >= 2)
				{
					const FVector Dir = (Storage.LanePoints[Lane.PointsEnd - 2] - Storage.LanePoints[Lane.PointsEnd - 1]).GetSafeNormal2D();
					if (!Dir.IsNearlyZero())
					{
						SumInwardDir += Dir;
					}
				}
			}
		}

		Binding.InwardDirection = SumInwardDir.IsNearlyZero() ? FVector::ForwardVector : SumInwardDir.GetSafeNormal2D();
		Binding.CrossSectionRight = FVector::CrossProduct(FVector::UpVector, Binding.InwardDirection).GetSafeNormal2D();
		if (Binding.CrossSectionRight.IsNearlyZero())
		{
			Binding.CrossSectionRight = FVector::RightVector;
		}

		// 投影该 Gate 全部入口与出口端点到横断面右向轴，估算红框路面物理总宽（两侧各加半车道 175cm）
		double MinRightProj = TNumericLimits<double>::Max();
		double MaxRightProj = TNumericLimits<double>::Lowest();
		auto AccumulateProj = [&Binding, &MinRightProj, &MaxRightProj](const FVector& Pos)
		{
			const double Proj = FVector::DotProduct(Pos - Binding.ResolvedAnchorLocation, Binding.CrossSectionRight);
			MinRightProj = FMath::Min(MinRightProj, Proj);
			MaxRightProj = FMath::Max(MaxRightProj, Proj);
		};
		for (const int32 EntryLaneIdx : Binding.EntryLaneIndices)
		{
			AccumulateProj(Storage.LanePoints[Storage.Lanes[EntryLaneIdx].PointsBegin]);
		}
		for (const int32 ExitLaneIdx : Binding.ExitLaneIndices)
		{
			AccumulateProj(Storage.LanePoints[Storage.Lanes[ExitLaneIdx].PointsEnd - 1]);
		}
		if (MinRightProj <= MaxRightProj)
		{
			Binding.EstimatedSectionWidthCm = FMath::Max(700.0f, static_cast<float>(MaxRightProj - MinRightProj) + 350.0f);
		}
		else
		{
			const int32 LaneTotal = FMath::Max(2, Binding.EntryLaneIndices.Num() + Binding.ExitLaneIndices.Num());
			Binding.EstimatedSectionWidthCm = static_cast<float>(LaneTotal) * 350.0f;
		}

		// 构建每条入口车道的精确几何锚点与完整进路口连续车道链（支持未切分单段路与 红框->过渡->蓝框 完整链填满预置）
		const float StopLineBufferCm = FMath::Max(120.0f, CVarTrafficStagingPreplaceStopLineKeepOutCm.GetValueOnAnyThread());
		Binding.EntryLaneAnchors.Reset();
		Binding.EntryLaneAnchors.Reserve(Binding.EntryLaneIndices.Num());
		FVector EntryPosSum = FVector::ZeroVector;
		double MinEntryProj = TNumericLimits<double>::Max();
		double MaxEntryProj = TNumericLimits<double>::Lowest();
		float AvgEntryLaneWidthCm = 350.0f;
		float WidthSum = 0.0f;

		for (const int32 EntryLaneIdx : Binding.EntryLaneIndices)
		{
			const FZoneLaneData& Lane = Storage.Lanes[EntryLaneIdx];
			if (Lane.PointsEnd - Lane.PointsBegin < 2)
			{
				continue;
			}

			FTrafficGateEntryLaneAnchor LaneAnchor;
			LaneAnchor.LaneIndex = EntryLaneIdx;
			LaneAnchor.StartPosition = Storage.LanePoints[Lane.PointsBegin];
			const FVector StartDir = (Storage.LanePoints[Lane.PointsBegin + 1] - Storage.LanePoints[Lane.PointsBegin]).GetSafeNormal2D();
			LaneAnchor.StartForward = StartDir.IsNearlyZero() ? Binding.InwardDirection : StartDir;
			LaneAnchor.LaneWidthCm = FMath::Max(250.0f, Lane.Width);
			float LaneLen = 0.0f;
			UE::ZoneGraph::Query::GetLaneLength(Storage, static_cast<uint32>(EntryLaneIdx), LaneLen);
			LaneAnchor.LaneLengthCm = LaneLen;

			// 沿 Outgoing 链接向前追踪直到路口多边形边界，串接整条进口道路段链（红框 -> 过渡 -> 蓝框）
			LaneAnchor.ApproachChainLaneIndices.Reset();
			LaneAnchor.ApproachChainLaneIndices.Add(EntryLaneIdx);
			float ChainTotalLength = LaneLen;
			int32 TraceLaneIdx = EntryLaneIdx;
			for (int32 Hop = 0; Hop < 4; ++Hop)
			{
				const FZoneLaneData& TraceLane = Storage.Lanes[TraceLaneIdx];
				const FVector TraceEndDir = (TraceLane.PointsEnd - TraceLane.PointsBegin >= 2)
					? (Storage.LanePoints[TraceLane.PointsEnd - 1] - Storage.LanePoints[TraceLane.PointsEnd - 2]).GetSafeNormal2D()
					: LaneAnchor.StartForward;

				int32 BestNextNonIntersectionLane = INDEX_NONE;
				double BestAlignmentDot = -2.0;
				bool bHitIntersection = false;

				for (int32 LinkIdx = TraceLane.LinksBegin; LinkIdx < TraceLane.LinksEnd; ++LinkIdx)
				{
					if (!Storage.LaneLinks.IsValidIndex(LinkIdx))
					{
						continue;
					}
					const FZoneLaneLinkData& Link = Storage.LaneLinks[LinkIdx];
					if (Link.Type != EZoneLaneLinkType::Outgoing || !Storage.Lanes.IsValidIndex(Link.DestLaneIndex))
					{
						continue;
					}
					const int32 DestZoneIdx = Storage.Lanes[Link.DestLaneIndex].ZoneIndex;
					if (!Storage.Zones.IsValidIndex(DestZoneIdx))
					{
						continue;
					}
					if (IsIntersectionZone[DestZoneIdx])
					{
						bHitIntersection = true;
						continue;
					}
					if (LaneAnchor.ApproachChainLaneIndices.Contains(Link.DestLaneIndex))
					{
						continue;
					}

					const FZoneLaneData& DestLane = Storage.Lanes[Link.DestLaneIndex];
					const FVector DestStartDir = (DestLane.PointsEnd - DestLane.PointsBegin >= 2)
						? (Storage.LanePoints[DestLane.PointsBegin + 1] - Storage.LanePoints[DestLane.PointsBegin]).GetSafeNormal2D()
						: TraceEndDir;
					const double AlignDot = FVector::DotProduct(TraceEndDir, DestStartDir);
					if (AlignDot > BestAlignmentDot)
					{
						BestAlignmentDot = AlignDot;
						BestNextNonIntersectionLane = Link.DestLaneIndex;
					}
				}

				if (bHitIntersection || BestNextNonIntersectionLane == INDEX_NONE)
				{
					break;
				}

				float NextLen = 0.0f;
				UE::ZoneGraph::Query::GetLaneLength(Storage, static_cast<uint32>(BestNextNonIntersectionLane), NextLen);
				LaneAnchor.ApproachChainLaneIndices.Add(BestNextNonIntersectionLane);
				ChainTotalLength += NextLen;
				TraceLaneIdx = BestNextNonIntersectionLane;
			}

			// 仅在停止线前留标准安全缓冲（默认 2.2m），让早高峰初始车阵直接填满整条进口道路面区域
			LaneAnchor.SafePreplaceEndDistCm = FMath::Max(0.0f, LaneLen - StopLineBufferCm);
			LaneAnchor.ApproachTotalLengthCm = FMath::Max(0.0f, ChainTotalLength - StopLineBufferCm);

			EntryPosSum += LaneAnchor.StartPosition;
			WidthSum += LaneAnchor.LaneWidthCm;
			const double EntryProj = FVector::DotProduct(LaneAnchor.StartPosition - Binding.ResolvedAnchorLocation, Binding.CrossSectionRight);
			MinEntryProj = FMath::Min(MinEntryProj, EntryProj);
			MaxEntryProj = FMath::Max(MaxEntryProj, EntryProj);

			Binding.EntryLaneAnchors.Add(LaneAnchor);
		}

		if (!Binding.EntryLaneAnchors.IsEmpty())
		{
			AvgEntryLaneWidthCm = WidthSum / static_cast<float>(Binding.EntryLaneAnchors.Num());
			Binding.EntryHalfAnchorLocation = EntryPosSum / static_cast<double>(Binding.EntryLaneAnchors.Num());
			Binding.EntryHalfWidthCm = FMath::Max(
				AvgEntryLaneWidthCm,
				static_cast<float>(MaxEntryProj - MinEntryProj) + AvgEntryLaneWidthCm);

			// 按沿横断面右向轴投影升序排列，保证发车台列下标从左到右与真实物理车道一一对应
			Binding.EntryLaneAnchors.Sort([&Binding](const FTrafficGateEntryLaneAnchor& A, const FTrafficGateEntryLaneAnchor& B)
			{
				const double ProjA = FVector::DotProduct(A.StartPosition - Binding.EntryHalfAnchorLocation, Binding.CrossSectionRight);
				const double ProjB = FVector::DotProduct(B.StartPosition - Binding.EntryHalfAnchorLocation, Binding.CrossSectionRight);
				if (!FMath::IsNearlyEqual(ProjA, ProjB, 1.0))
				{
					return ProjA < ProjB;
				}
				return A.LaneIndex < B.LaneIndex;
			});
		}
		else
		{
			Binding.EntryHalfAnchorLocation = Binding.ResolvedAnchorLocation;
			Binding.EntryHalfWidthCm = Binding.EstimatedSectionWidthCm * 0.5f;
		}
	}

	// 4. 构建反向行进邻接表（仅沿 Outgoing/Incoming 拓扑，忽略相邻换道链接）
	TArray<TArray<int32>> ReverseAdj;
	ReverseAdj.SetNum(CachedLaneCount);
	for (int32 LaneIdx = 0; LaneIdx < CachedLaneCount; ++LaneIdx)
	{
		const FZoneLaneData& Lane = Storage.Lanes[LaneIdx];
		for (int32 LinkIdx = Lane.LinksBegin; LinkIdx < Lane.LinksEnd; ++LinkIdx)
		{
			if (!Storage.LaneLinks.IsValidIndex(LinkIdx))
			{
				continue;
			}
			const FZoneLaneLinkData& Link = Storage.LaneLinks[LinkIdx];
			if (Link.Type == EZoneLaneLinkType::Outgoing && Storage.Lanes.IsValidIndex(Link.DestLaneIndex))
			{
				ReverseAdj[Link.DestLaneIndex].AddUnique(LaneIdx);
			}
		}
	}

	// 4B. 计算每条非路口车道末端到前方最近路口边界的下游累计长度（用于精确对齐视觉实线/虚线分区边界）
	{
		TArray<int32> DistQueue;
		DistQueue.Reserve(CachedLaneCount);

		for (int32 LaneIdx = 0; LaneIdx < CachedLaneCount; ++LaneIdx)
		{
			if (LaneIsIntersectionBits[LaneIdx])
			{
				continue;
			}
			const FZoneLaneData& Lane = Storage.Lanes[LaneIdx];
			for (int32 LinkIdx = Lane.LinksBegin; LinkIdx < Lane.LinksEnd; ++LinkIdx)
			{
				if (!Storage.LaneLinks.IsValidIndex(LinkIdx))
				{
					continue;
				}
				const FZoneLaneLinkData& Link = Storage.LaneLinks[LinkIdx];
				if (Link.Type == EZoneLaneLinkType::Outgoing
					&& Storage.Lanes.IsValidIndex(Link.DestLaneIndex)
					&& LaneIsIntersectionBits[Link.DestLaneIndex])
				{
					LaneDistToNextIntersectionFromEnd[LaneIdx] = 0.0f;
					DistQueue.Add(LaneIdx);
					break;
				}
			}
		}

		// 沿非路口 ReverseAdj 反向传播最短下游距路口距离（覆盖 红框 -> 过渡 -> 蓝框 链与串联路段）
		int32 Head = 0;
		while (Head < DistQueue.Num())
		{
			const int32 CurrLane = DistQueue[Head++];
			const float DistThroughCurr = LaneDistToNextIntersectionFromEnd[CurrLane] + LaneLengthCache[CurrLane];
			for (const int32 PrevLane : ReverseAdj[CurrLane])
			{
				if (LaneIsIntersectionBits[PrevLane])
				{
					continue;
				}
				if (DistThroughCurr + 1.0f < LaneDistToNextIntersectionFromEnd[PrevLane])
				{
					LaneDistToNextIntersectionFromEnd[PrevLane] = DistThroughCurr;
					DistQueue.Add(PrevLane);
				}
			}
		}
	}

	// 5. 对每个 TargetGate 执行多源反向 BFS（直达跳数）与分层变道代价反向搜索（车道级导航）
	const int32 NumGates = ResolvedGates.Num();
	MinHopsFlat.Init(UnreachableHops, CachedLaneCount * NumGates);
	NextIntersectionTurnMaskFlat.Init(0, CachedLaneCount * NumGates);
	MinLaneChangesFlat.Init(UnreachableLaneChanges, CachedLaneCount * NumGates);
	RecommendedShiftDirFlat.Init(0, CachedLaneCount * NumGates);

	TArray<int32> BfsQueue;
	BfsQueue.Reserve(CachedLaneCount);
	TArray<uint16> CombinedHops;
	TArray<int32> CurrentChangeLayer;
	TArray<int32> NextChangeLayer;
	CurrentChangeLayer.Reserve(CachedLaneCount);
	NextChangeLayer.Reserve(CachedLaneCount);

	for (int32 GateIdx = 0; GateIdx < NumGates; ++GateIdx)
	{
		BfsQueue.Reset();
		const FTrafficResolvedGateBinding& Gate = ResolvedGates[GateIdx];

		for (const int32 ExitLaneIdx : Gate.ExitLaneIndices)
		{
			if (Storage.Lanes.IsValidIndex(ExitLaneIdx))
			{
				const int32 FlatIdx = FlatIndex(ExitLaneIdx, GateIdx);
				if (MinHopsFlat[FlatIdx] == UnreachableHops)
				{
					MinHopsFlat[FlatIdx] = 0;
					BfsQueue.Add(ExitLaneIdx);
				}
			}
		}

		// Step A: 反向 BFS 求不经变道的全局直达最短跳数（BfsQueue 天然按 MinHops 非递减序排列）
		int32 QueueHead = 0;
		while (QueueHead < BfsQueue.Num())
		{
			const int32 CurrLane = BfsQueue[QueueHead++];
			const uint16 CurrHops = MinHopsFlat[FlatIndex(CurrLane, GateIdx)];
			if (CurrHops >= UnreachableHops - 1)
			{
				continue;
			}
			const uint16 NextHops = static_cast<uint16>(CurrHops + 1);

			for (const int32 PrevLane : ReverseAdj[CurrLane])
			{
				const int32 PrevFlatIdx = FlatIndex(PrevLane, GateIdx);
				if (MinHopsFlat[PrevFlatIdx] == UnreachableHops)
				{
					MinHopsFlat[PrevFlatIdx] = NextHops;
					BfsQueue.Add(PrevLane);
				}
			}
		}

		// Step B: 沿 BfsQueue（MinHops 从 0 递增的严格无环拓扑序）汇总最近前方路口所需转向掩码
		for (const int32 LaneIdx : BfsQueue)
		{
			const int32 FlatIdx = FlatIndex(LaneIdx, GateIdx);
			if (LaneIsIntersectionBits[LaneIdx])
			{
				NextIntersectionTurnMaskFlat[FlatIdx] = TrafficSignalUtils::SlotTypeToTurnFlags(Storage.Lanes[LaneIdx].TurnType);
				continue;
			}

			const uint16 MyHops = MinHopsFlat[FlatIdx];
			if (MyHops == 0)
			{
				NextIntersectionTurnMaskFlat[FlatIdx] = 0;
				continue;
			}

			int32 IntersectionTurnMask = 0;
			int32 DownstreamInheritedMask = 0;
			const FZoneLaneData& Lane = Storage.Lanes[LaneIdx];

			for (int32 LinkIdx = Lane.LinksBegin; LinkIdx < Lane.LinksEnd; ++LinkIdx)
			{
				if (!Storage.LaneLinks.IsValidIndex(LinkIdx))
				{
					continue;
				}
				const FZoneLaneLinkData& Link = Storage.LaneLinks[LinkIdx];
				if (Link.Type != EZoneLaneLinkType::Outgoing || !Storage.Lanes.IsValidIndex(Link.DestLaneIndex))
				{
					continue;
				}
				const int32 DestLane = Link.DestLaneIndex;
				const int32 DestFlatIdx = FlatIndex(DestLane, GateIdx);
				const uint16 DestHops = MinHopsFlat[DestFlatIdx];
				if (DestHops >= MyHops)
				{
					// 仅沿严格逼近目标出口的方向聚合，天然杜绝环路和回头转向污染
					continue;
				}

				if (LaneIsIntersectionBits[DestLane])
				{
					IntersectionTurnMask |= TrafficSignalUtils::SlotTypeToTurnFlags(Storage.Lanes[DestLane].TurnType);
				}
				else
				{
					DownstreamInheritedMask |= NextIntersectionTurnMaskFlat[DestFlatIdx];
				}
			}

			NextIntersectionTurnMaskFlat[FlatIdx] = (IntersectionTurnMask != 0) ? IntersectionTurnMask : DownstreamInheritedMask;
		}

		// Step C: 按变道次数分层的 O(V+E) 反向导航搜索，计算同向换道的最少变道次数与推荐变道方向
		CombinedHops.Init(UnreachableHops, CachedLaneCount);
		CurrentChangeLayer.Reset();
		for (const int32 DirectLane : BfsQueue)
		{
			const int32 FlatIdx = FlatIndex(DirectLane, GateIdx);
			MinLaneChangesFlat[FlatIdx] = 0;
			RecommendedShiftDirFlat[FlatIdx] = 0;
			CombinedHops[DirectLane] = MinHopsFlat[FlatIdx];
			CurrentChangeLayer.Add(DirectLane);
		}

		constexpr uint8 MaxLaneChangeDepth = 8;
		for (uint8 Changes = 1; Changes <= MaxLaneChangeDepth && !CurrentChangeLayer.IsEmpty(); ++Changes)
		{
			NextChangeLayer.Reset();

			auto TryLateralRelax = [&](const int32 SrcLane, const int32 DestLane, const int8 ShiftDirFromSrcToDest)
			{
				if (SrcLane == INDEX_NONE || LaneIsIntersectionBits[SrcLane] || LaneIsTransitionBits[SrcLane])
				{
					return;
				}
				const int32 SrcFlat = FlatIndex(SrcLane, GateIdx);
				const uint16 DestHops = CombinedHops[DestLane];
				if (MinLaneChangesFlat[SrcFlat] > Changes)
				{
					MinLaneChangesFlat[SrcFlat] = Changes;
					RecommendedShiftDirFlat[SrcFlat] = ShiftDirFromSrcToDest;
					CombinedHops[SrcLane] = DestHops;
					NextChangeLayer.Add(SrcLane);
				}
				else if (MinLaneChangesFlat[SrcFlat] == Changes && DestHops < CombinedHops[SrcLane])
				{
					RecommendedShiftDirFlat[SrcFlat] = ShiftDirFromSrcToDest;
					CombinedHops[SrcLane] = DestHops;
				}
			};

			// 1) 从 Changes-1 层沿同向相邻车道横向反推 1 次变道
			for (const int32 DestLane : CurrentChangeLayer)
			{
				if (LaneIsIntersectionBits[DestLane] || LaneIsTransitionBits[DestLane])
				{
					continue;
				}
				// DestLane 左侧的相邻道 -> 需向右变道 (+1) 才能进入 DestLane
				const int32 LeftNeighbor = LaneLeftAdjacent[DestLane];
				if (LeftNeighbor != INDEX_NONE && LaneRightAdjacent[LeftNeighbor] == DestLane)
				{
					TryLateralRelax(LeftNeighbor, DestLane, +1);
				}
				// DestLane 右侧的相邻道 -> 需向左变道 (-1) 才能进入 DestLane
				const int32 RightNeighbor = LaneRightAdjacent[DestLane];
				if (RightNeighbor != INDEX_NONE && LaneLeftAdjacent[RightNeighbor] == DestLane)
				{
					TryLateralRelax(RightNeighbor, DestLane, -1);
				}
			}

			if (NextChangeLayer.IsEmpty())
			{
				break;
			}

			// 2) 在本变道次数层内沿 Outgoing 反向继续向上游传递（上游跨路口段标记为 ShiftDir=0，进入下游段后再变道）
			NextChangeLayer.Sort([&CombinedHops](const int32 A, const int32 B)
			{
				if (CombinedHops[A] != CombinedHops[B])
				{
					return CombinedHops[A] < CombinedHops[B];
				}
				return A < B;
			});

			int32 LayerHead = 0;
			while (LayerHead < NextChangeLayer.Num())
			{
				const int32 CurrLane = NextChangeLayer[LayerHead++];
				const uint16 CurrHops = CombinedHops[CurrLane];
				if (CurrHops >= UnreachableHops - 1)
				{
					continue;
				}
				const uint16 PrevNewHops = static_cast<uint16>(CurrHops + 1);
				for (const int32 PrevLane : ReverseAdj[CurrLane])
				{
					const int32 PrevFlat = FlatIndex(PrevLane, GateIdx);
					if (MinLaneChangesFlat[PrevFlat] > Changes)
					{
						MinLaneChangesFlat[PrevFlat] = Changes;
						RecommendedShiftDirFlat[PrevFlat] = 0;
						CombinedHops[PrevLane] = PrevNewHops;
						NextChangeLayer.Add(PrevLane);
					}
					else if (MinLaneChangesFlat[PrevFlat] == Changes
						&& RecommendedShiftDirFlat[PrevFlat] == 0
						&& PrevNewHops < CombinedHops[PrevLane])
					{
						CombinedHops[PrevLane] = PrevNewHops;
					}
				}
			}

			Swap(CurrentChangeLayer, NextChangeLayer);
		}
	}

	bIsBuilt = true;
	return true;
}

int32 FTrafficODRoutingTable::GetExitGateIndexForLane(const int32 LaneIndex) const
{
	return LaneToExitGateIndex.IsValidIndex(LaneIndex) ? LaneToExitGateIndex[LaneIndex] : INDEX_NONE;
}

int32 FTrafficODRoutingTable::GetEntryGateIndexForLane(const int32 LaneIndex) const
{
	return LaneToEntryGateIndex.IsValidIndex(LaneIndex) ? LaneToEntryGateIndex[LaneIndex] : INDEX_NONE;
}

bool FTrafficODRoutingTable::IsIntersectionLane(const int32 LaneIndex) const
{
	return LaneIsIntersectionBits.IsValidIndex(LaneIndex) && LaneIsIntersectionBits[LaneIndex];
}

bool FTrafficODRoutingTable::IsTransitionLane(const int32 LaneIndex) const
{
	return LaneIsTransitionBits.IsValidIndex(LaneIndex) && LaneIsTransitionBits[LaneIndex];
}

float FTrafficODRoutingTable::GetCachedLaneLength(const int32 LaneIndex) const
{
	return LaneLengthCache.IsValidIndex(LaneIndex) ? LaneLengthCache[LaneIndex] : 0.0f;
}

int32 FTrafficODRoutingTable::GetAdjacentSameDirLane(const int32 LaneIndex, const int8 ShiftDir) const
{
	if (!bIsBuilt || LaneIndex < 0 || LaneIndex >= CachedLaneCount || ShiftDir == 0)
	{
		return INDEX_NONE;
	}
	return (ShiftDir < 0) ? LaneLeftAdjacent[LaneIndex] : LaneRightAdjacent[LaneIndex];
}

float FTrafficODRoutingTable::GetDistToNextIntersectionFromEnd(const int32 LaneIndex) const
{
	return LaneDistToNextIntersectionFromEnd.IsValidIndex(LaneIndex)
		? LaneDistToNextIntersectionFromEnd[LaneIndex]
		: FLT_MAX;
}

uint16 FTrafficODRoutingTable::GetMinHopsToGate(const int32 LaneIndex, const int32 TargetGateIndex) const
{
	if (!bIsBuilt || LaneIndex < 0 || LaneIndex >= CachedLaneCount || !ResolvedGates.IsValidIndex(TargetGateIndex))
	{
		return UnreachableHops;
	}
	return MinHopsFlat[FlatIndex(LaneIndex, TargetGateIndex)];
}

uint8 FTrafficODRoutingTable::GetMinLaneChangesToGate(const int32 LaneIndex, const int32 TargetGateIndex) const
{
	if (!bIsBuilt || LaneIndex < 0 || LaneIndex >= CachedLaneCount || !ResolvedGates.IsValidIndex(TargetGateIndex))
	{
		return UnreachableLaneChanges;
	}
	return MinLaneChangesFlat[FlatIndex(LaneIndex, TargetGateIndex)];
}

int8 FTrafficODRoutingTable::GetRecommendedLaneShiftDir(const int32 LaneIndex, const int32 TargetGateIndex) const
{
	if (!bIsBuilt || LaneIndex < 0 || LaneIndex >= CachedLaneCount || !ResolvedGates.IsValidIndex(TargetGateIndex))
	{
		return 0;
	}
	return RecommendedShiftDirFlat[FlatIndex(LaneIndex, TargetGateIndex)];
}

void FTrafficODRoutingTable::SetRoadMarkingBoundsOverrideCm(
	const float InSolidApproachLenCm,
	const float InStopLineSetbackCm)
{
	OverrideSolidApproachLengthCm = (InSolidApproachLenCm >= 0.0f) ? InSolidApproachLenCm : -1.0f;
	OverrideStopLineSetbackCm = (InStopLineSetbackCm >= 0.0f) ? InStopLineSetbackCm : -1.0f;
}

float FTrafficODRoutingTable::GetEffectiveSolidApproachLineLengthCm() const
{
	return (OverrideSolidApproachLengthCm >= 0.0f)
		? OverrideSolidApproachLengthCm
		: GetSolidApproachLineLengthCm();
}

float FTrafficODRoutingTable::GetEffectiveStopLineSetbackCm() const
{
	return (OverrideStopLineSetbackCm >= 0.0f)
		? OverrideStopLineSetbackCm
		: GetStopLineSetbackCm();
}

FTrafficLaneChangeAdvice FTrafficODRoutingTable::EvaluateLaneChangeAdvice(
	const int32 LaneIndex,
	const float LeftDistanceCm,
	const int32 TargetGateIndex,
	const int32 BehaviorTagFlags) const
{
	FTrafficLaneChangeAdvice Advice;
	if (!bIsBuilt || LaneIndex < 0 || LaneIndex >= CachedLaneCount || !ResolvedGates.IsValidIndex(TargetGateIndex))
	{
		return Advice;
	}

	const float SafeLeftCm = FMath::Max(0.0f, LeftDistanceCm);
	const float DistFromEndCm = LaneDistToNextIntersectionFromEnd[LaneIndex];
	Advice.DistToIntersectionFromEndCm = DistFromEndCm;
	Advice.TotalDistToIntersectionCm = (DistFromEndCm < FLT_MAX * 0.5f)
		? (SafeLeftCm + DistFromEndCm)
		: FLT_MAX;

	const bool bIsAggressive = (BehaviorTagFlags & static_cast<int32>(ETrafficVehicleBehaviorTags::AggressiveCutter)) != 0;
	Advice.EffectiveSolidBoundaryCm = bIsAggressive
		? GetAggressiveCutterKeepOutCm()
		: (GetEffectiveStopLineSetbackCm() + GetEffectiveSolidApproachLineLengthCm());

	const uint8 MinChanges = MinLaneChangesFlat[FlatIndex(LaneIndex, TargetGateIndex)];
	Advice.RequiredLaneChanges = MinChanges;
	if (MinChanges == 0)
	{
		Advice.RecommendedShiftDir = 0;
		Advice.NextAdjacentLaneIndex = INDEX_NONE;
		Advice.Feasibility = EODLaneChangeFeasibility::DirectReachable;
		return Advice;
	}

	if (MinChanges == UnreachableLaneChanges)
	{
		Advice.RecommendedShiftDir = 0;
		Advice.NextAdjacentLaneIndex = INDEX_NONE;
		Advice.Feasibility = EODLaneChangeFeasibility::UnreachableOnRoad;
		return Advice;
	}

	if (!IsAutonomousLaneChangeEnabled())
	{
		Advice.RecommendedShiftDir = 0;
		Advice.NextAdjacentLaneIndex = INDEX_NONE;
		Advice.Feasibility = EODLaneChangeFeasibility::BlockedBySolidLineOrDistance;
		return Advice;
	}

	const int8 ShiftDir = RecommendedShiftDirFlat[FlatIndex(LaneIndex, TargetGateIndex)];
	Advice.RecommendedShiftDir = ShiftDir;

	// 多路口场景：当前车道沿 Outgoing 驶入下游路段后再变道，本段暂无需横向变道
	if (ShiftDir == 0)
	{
		Advice.NextAdjacentLaneIndex = INDEX_NONE;
		Advice.Feasibility = EODLaneChangeFeasibility::ReachableViaLaneChange;
		return Advice;
	}

	// 路口多边形与过渡段内禁止横向跨车道变道
	if (LaneIsIntersectionBits[LaneIndex] || LaneIsTransitionBits[LaneIndex])
	{
		Advice.NextAdjacentLaneIndex = INDEX_NONE;
		Advice.Feasibility = EODLaneChangeFeasibility::BlockedBySolidLineOrDistance;
		return Advice;
	}

	const int32 AdjLane = GetAdjacentSameDirLane(LaneIndex, ShiftDir);
	if (AdjLane == INDEX_NONE)
	{
		Advice.Feasibility = EODLaneChangeFeasibility::UnreachableOnRoad;
		return Advice;
	}
	Advice.NextAdjacentLaneIndex = AdjLane;

	const float NeededDistCm = static_cast<float>(MinChanges) * GetMinDistPerLaneChangeCm();
	if (Advice.TotalDistToIntersectionCm >= FLT_MAX * 0.5f)
	{
		// 下游无路口（如出口段），只要本车道剩余长度够完成变道即可
		Advice.Feasibility = (SafeLeftCm >= NeededDistCm)
			? EODLaneChangeFeasibility::ReachableViaLaneChange
			: EODLaneChangeFeasibility::BlockedBySolidLineOrDistance;
		return Advice;
	}

	const float AvailableDashedDistCm = Advice.TotalDistToIntersectionCm - Advice.EffectiveSolidBoundaryCm;
	if (AvailableDashedDistCm >= NeededDistCm)
	{
		Advice.Feasibility = EODLaneChangeFeasibility::ReachableViaLaneChange;
	}
	else
	{
		Advice.Feasibility = EODLaneChangeFeasibility::BlockedBySolidLineOrDistance;
	}
	return Advice;
}

int32 FTrafficODRoutingTable::GetNextIntersectionTurnMask(const int32 LaneIndex, const int32 TargetGateIndex) const
{
	if (!bIsBuilt || LaneIndex < 0 || LaneIndex >= CachedLaneCount || !ResolvedGates.IsValidIndex(TargetGateIndex))
	{
		return 0;
	}
	return NextIntersectionTurnMaskFlat[FlatIndex(LaneIndex, TargetGateIndex)];
}

int32 FTrafficODRoutingTable::ChooseNextLaneForTargetGate(
	const FZoneGraphStorage& Storage,
	const int32 CurLaneIndex,
	const int32 TargetGateIndex,
	TFunctionRef<int32(int32)> GetLaneQueueCount,
	const int32 TieBreakSeed,
	TArray<int32>* OutReachableCandidates) const
{
	if (OutReachableCandidates)
	{
		OutReachableCandidates->Reset();
	}

	if (!bIsBuilt || !Storage.Lanes.IsValidIndex(CurLaneIndex) || !ResolvedGates.IsValidIndex(TargetGateIndex))
	{
		return INDEX_NONE;
	}

	const FZoneLaneData& CurLane = Storage.Lanes[CurLaneIndex];
	uint16 BestHops = UnreachableHops;
	TArray<int32, TInlineAllocator<8>> AllReachable;

	for (int32 LinkIdx = CurLane.LinksBegin; LinkIdx < CurLane.LinksEnd; ++LinkIdx)
	{
		if (!Storage.LaneLinks.IsValidIndex(LinkIdx))
		{
			continue;
		}
		const FZoneLaneLinkData& Link = Storage.LaneLinks[LinkIdx];
		if (Link.Type != EZoneLaneLinkType::Outgoing || !Storage.Lanes.IsValidIndex(Link.DestLaneIndex))
		{
			continue;
		}

		const uint16 DestHops = GetMinHopsToGate(Link.DestLaneIndex, TargetGateIndex);
		if (DestHops == UnreachableHops)
		{
			continue;
		}

		AllReachable.Add(Link.DestLaneIndex);
		if (DestHops < BestHops)
		{
			BestHops = DestHops;
		}
	}

	if (AllReachable.IsEmpty())
	{
		// 多路口走廊支持：若当前车道无直达 Outgoing，但下游某路段可通过自主变道抵达目标出口，
		// 则优先沿 MinLaneChanges 最小的 Outgoing 前进（进入下游虚线区后再执行横向变道）。
		if (!IsAutonomousLaneChangeEnabled())
		{
			return INDEX_NONE;
		}

		uint8 BestChanges = UnreachableLaneChanges;
		TArray<int32, TInlineAllocator<8>> ChangeCandidates;
		for (int32 LinkIdx = CurLane.LinksBegin; LinkIdx < CurLane.LinksEnd; ++LinkIdx)
		{
			if (!Storage.LaneLinks.IsValidIndex(LinkIdx))
			{
				continue;
			}
			const FZoneLaneLinkData& Link = Storage.LaneLinks[LinkIdx];
			if (Link.Type != EZoneLaneLinkType::Outgoing || !Storage.Lanes.IsValidIndex(Link.DestLaneIndex))
			{
				continue;
			}
			const uint8 DestChanges = GetMinLaneChangesToGate(Link.DestLaneIndex, TargetGateIndex);
			if (DestChanges == UnreachableLaneChanges)
			{
				continue;
			}
			if (DestChanges < BestChanges)
			{
				BestChanges = DestChanges;
				ChangeCandidates.Reset();
				ChangeCandidates.Add(Link.DestLaneIndex);
			}
			else if (DestChanges == BestChanges)
			{
				ChangeCandidates.Add(Link.DestLaneIndex);
			}
		}

		if (ChangeCandidates.IsEmpty())
		{
			return INDEX_NONE;
		}

		int32 MinQ = MAX_int32;
		for (const int32 CandLane : ChangeCandidates)
		{
			MinQ = FMath::Min(MinQ, FMath::Max(0, GetLaneQueueCount(CandLane)));
		}
		TArray<int32, TInlineAllocator<8>> BalancedChange;
		for (const int32 CandLane : ChangeCandidates)
		{
			if (FMath::Max(0, GetLaneQueueCount(CandLane)) == MinQ)
			{
				BalancedChange.Add(CandLane);
			}
		}
		BalancedChange.Sort();
		if (OutReachableCandidates)
		{
			OutReachableCandidates->Append(ChangeCandidates.GetData(), ChangeCandidates.Num());
		}
		if (BalancedChange.Num() == 1)
		{
			return BalancedChange[0];
		}
		const uint32 PickChangeIdx = static_cast<uint32>(TieBreakSeed >= 0 ? TieBreakSeed : -TieBreakSeed)
			% static_cast<uint32>(BalancedChange.Num());
		return BalancedChange[static_cast<int32>(PickChangeIdx)];
	}

	// 优先仅保留最短跳数层的候选，避免在有直达路径时绕远路
	TArray<int32, TInlineAllocator<8>> BestTierCandidates;
	int32 MinQueue = MAX_int32;
	for (const int32 CandLane : AllReachable)
	{
		if (GetMinHopsToGate(CandLane, TargetGateIndex) == BestHops)
		{
			BestTierCandidates.Add(CandLane);
			const int32 Queue = FMath::Max(0, GetLaneQueueCount(CandLane));
			MinQueue = FMath::Min(MinQueue, Queue);
		}
	}

	TArray<int32, TInlineAllocator<8>> BalancedCandidates;
	for (const int32 CandLane : BestTierCandidates)
	{
		if (FMath::Max(0, GetLaneQueueCount(CandLane)) == MinQueue)
		{
			BalancedCandidates.Add(CandLane);
		}
	}

	BalancedCandidates.Sort();
	if (OutReachableCandidates)
	{
		OutReachableCandidates->Append(BestTierCandidates.GetData(), BestTierCandidates.Num());
	}

	if (BalancedCandidates.Num() == 1)
	{
		return BalancedCandidates[0];
	}

	const uint32 PickIdx = static_cast<uint32>(TieBreakSeed >= 0 ? TieBreakSeed : -TieBreakSeed) % static_cast<uint32>(BalancedCandidates.Num());
	return BalancedCandidates[static_cast<int32>(PickIdx)];
}

int32 FTrafficODRoutingTable::ChooseSpawnLaneForOriginGate(
	const int32 OriginGateIndex,
	const int32 TargetGateIndex,
	TFunctionRef<bool(int32)> IsLaneClearForSpawn,
	TFunctionRef<int32(int32)> GetLaneQueueCount,
	bool& OutIsRouteReachable) const
{
	OutIsRouteReachable = false;

	if (!bIsBuilt || !ResolvedGates.IsValidIndex(OriginGateIndex) || !ResolvedGates.IsValidIndex(TargetGateIndex))
	{
		return INDEX_NONE;
	}

	const TArray<int32>& EntryLanes = ResolvedGates[OriginGateIndex].EntryLaneIndices;
	if (EntryLanes.IsEmpty())
	{
		return INDEX_NONE;
	}

	TArray<int32, TInlineAllocator<8>> ReachableEntries;
	for (const int32 EntryLane : EntryLanes)
	{
		if (IsLaneReachableToGate(EntryLane, TargetGateIndex))
		{
			ReachableEntries.Add(EntryLane);
		}
	}

	OutIsRouteReachable = !ReachableEntries.IsEmpty();
	const TConstArrayView<int32> CandidatePool = OutIsRouteReachable
		? TConstArrayView<int32>(ReachableEntries)
		: TConstArrayView<int32>(EntryLanes);

	int32 BestLane = INDEX_NONE;
	int32 BestQueue = MAX_int32;

	for (const int32 EntryLane : CandidatePool)
	{
		if (!IsLaneClearForSpawn(EntryLane))
		{
			continue;
		}
		const int32 Queue = FMath::Max(0, GetLaneQueueCount(EntryLane));
		if (Queue < BestQueue || (Queue == BestQueue && (BestLane == INDEX_NONE || EntryLane < BestLane)))
		{
			BestQueue = Queue;
			BestLane = EntryLane;
		}
	}

	return BestLane;
}

bool FTrafficODRoutingTable::ExpandDemandSchedule(
	const FTrafficDemandSchedule& Schedule,
	const FTrafficODRoutingTable& RoutingTable,
	const TConstArrayView<float> VehicleTypeWeights,
	TArray<FTrafficScheduledVehicle>& OutScheduledVehicles,
	FString& OutError,
	TFunctionRef<int32(const TSoftObjectPtr<UMassEntityConfigAsset>&, int32)> ResolveExplicitVehicleType)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(FTrafficODRoutingTable_ExpandDemandSchedule);
	OutScheduledVehicles.Reset();
	OutError.Reset();

	if (!RoutingTable.IsBuilt())
	{
		OutError = TEXT("OD 路由表尚未构建，无法展开车流排班。");
		return false;
	}

	const bool bUseExplicit = Schedule.bPreferExplicitPlacedVehicles && !Schedule.ExplicitPlacedVehicles.IsEmpty();
	const bool bExpandWaves = !bUseExplicit || Schedule.bIncludeWavesAfterExplicitVehicles;

	if (!bUseExplicit && Schedule.Waves.IsEmpty() && !Schedule.HeroVehicle.bEnabled)
	{
		OutError = TEXT("关卡既无显式摆车，也无 OD 发车波次且未启用主角通勤车。");
		return false;
	}

	int32 EstimatedTotal = bUseExplicit ? Schedule.ExplicitPlacedVehicles.Num() : 0;
	if (bExpandWaves)
	{
		EstimatedTotal += Schedule.HeroVehicle.bEnabled ? 1 : 0;
		for (const FTrafficODWaveEntry& Wave : Schedule.Waves)
		{
			EstimatedTotal += FMath::Max(0, Wave.VehicleCount);
		}
	}
	OutScheduledVehicles.Reserve(EstimatedTotal);

	bool bExplicitContainsHero = false;

	// 1. 优先展开编辑器手动摆放的显式车辆列表（支持入口道与内部路段，零依赖易变 LaneIndex）
	if (bUseExplicit)
	{
		for (int32 ExplicitIdx = 0; ExplicitIdx < Schedule.ExplicitPlacedVehicles.Num(); ++ExplicitIdx)
		{
			const FTrafficPlacedVehicleSpec& Placed = Schedule.ExplicitPlacedVehicles[ExplicitIdx];
			const int32 TargetIdx = RoutingTable.FindGateIndexById(Placed.TargetGateId);
			if (TargetIdx == INDEX_NONE)
			{
				OutError = FString::Printf(
					TEXT("显式摆车 #%d 的目的地出口 '%s' 未绑定到当前路网（可能已被拼关接缝吸收，请重新指定终点代号）。"),
					ExplicitIdx, *Placed.TargetGateId.ToString());
				OutScheduledVehicles.Reset();
				return false;
			}

			// OriginGateId 允许为空（摆在非入口内部路段时由几何坐标近邻落位）
			const int32 OriginIdx = (Placed.OriginGateId != NAME_None)
				? RoutingTable.FindGateIndexById(Placed.OriginGateId)
				: INDEX_NONE;

			FTrafficScheduledVehicle Entry;
			Entry.bIsPlayerHeroVehicle = Placed.bIsPlayerHeroVehicle && !bExplicitContainsHero;
			if (Entry.bIsPlayerHeroVehicle)
			{
				bExplicitContainsHero = true;
			}
			Entry.OriginGateId = Placed.OriginGateId;
			Entry.TargetGateId = Placed.TargetGateId;
			Entry.OriginGateIndex = OriginIdx;
			Entry.TargetGateIndex = TargetIdx;
			Entry.ScheduledSpawnTime = 0.0f;
			Entry.WaveIndex = -2; // 显式摆车优先序
			Entry.IndexInWave = ExplicitIdx;
			Entry.ExplicitPlacementIndex = ExplicitIdx;

			const int32 ResolvedTypeIdx = ResolveExplicitVehicleType(Placed.VehicleConfigAsset, Placed.VehicleTypeIndex);
			Entry.VehicleTypeIndex = VehicleTypeWeights.IsEmpty()
				? FMath::Max(0, ResolvedTypeIdx)
				: FMath::Clamp(ResolvedTypeIdx, 0, VehicleTypeWeights.Num() - 1);
			Entry.PaintRandomFraction = FMath::Clamp(Placed.PaintRandomFraction, 0.04f, 0.96f);
			Entry.BehaviorTagFlags = Placed.BehaviorTagFlags;

			OutScheduledVehicles.Add(MoveTemp(Entry));
		}
	}

	// 2. 校验并合入主角通勤车（若显式摆车中已放置主角车则不重复创建）
	if (!bExplicitContainsHero && Schedule.HeroVehicle.bEnabled)
	{
		const int32 HeroOriginIdx = RoutingTable.FindGateIndexById(Schedule.HeroVehicle.OriginGateId);
		if (HeroOriginIdx == INDEX_NONE)
		{
			OutError = FString::Printf(TEXT("主角通勤车的起点入口 '%s' 未绑定到当前路网。"), *Schedule.HeroVehicle.OriginGateId.ToString());
			OutScheduledVehicles.Reset();
			return false;
		}
		const int32 HeroTargetIdx = RoutingTable.FindGateIndexById(Schedule.HeroVehicle.TargetGateId);
		if (HeroTargetIdx == INDEX_NONE)
		{
			OutError = FString::Printf(TEXT("主角通勤车的目标出口 '%s' 未绑定到当前路网。"), *Schedule.HeroVehicle.TargetGateId.ToString());
			OutScheduledVehicles.Reset();
			return false;
		}
		if (HeroOriginIdx == HeroTargetIdx)
		{
			OutError = FString::Printf(TEXT("主角通勤车的起点与目标出口相同（'%s'）。"), *Schedule.HeroVehicle.OriginGateId.ToString());
			OutScheduledVehicles.Reset();
			return false;
		}

		FTrafficScheduledVehicle HeroEntry;
		HeroEntry.bIsPlayerHeroVehicle = true;
		HeroEntry.OriginGateId = Schedule.HeroVehicle.OriginGateId;
		HeroEntry.TargetGateId = Schedule.HeroVehicle.TargetGateId;
		HeroEntry.OriginGateIndex = HeroOriginIdx;
		HeroEntry.TargetGateIndex = HeroTargetIdx;
		HeroEntry.ScheduledSpawnTime = FMath::Max(0.0f, Schedule.HeroVehicle.ScheduledSpawnTime);
		HeroEntry.WaveIndex = -1;
		HeroEntry.IndexInWave = 0;
		HeroEntry.VehicleTypeIndex = VehicleTypeWeights.IsEmpty()
			? FMath::Max(0, Schedule.HeroVehicle.VehicleTypeIndex)
			: FMath::Clamp(Schedule.HeroVehicle.VehicleTypeIndex, 0, VehicleTypeWeights.Num() - 1);
		OutScheduledVehicles.Add(MoveTemp(HeroEntry));
	}

	if (bExpandWaves)
	{
		for (int32 WaveIdx = 0; WaveIdx < Schedule.Waves.Num(); ++WaveIdx)
		{
			const FTrafficODWaveEntry& Wave = Schedule.Waves[WaveIdx];
			if (Wave.VehicleCount <= 0)
			{
				continue;
			}

			const int32 OriginIdx = RoutingTable.FindGateIndexById(Wave.OriginGateId);
			if (OriginIdx == INDEX_NONE)
			{
				OutError = FString::Printf(TEXT("波次 #%d 的起点入口 '%s' 未绑定到当前路网。"), WaveIdx, *Wave.OriginGateId.ToString());
				OutScheduledVehicles.Reset();
				return false;
			}

			const int32 TargetIdx = RoutingTable.FindGateIndexById(Wave.TargetGateId);
			if (TargetIdx == INDEX_NONE)
			{
				OutError = FString::Printf(TEXT("波次 #%d 的目标出口 '%s' 未绑定到当前路网。"), WaveIdx, *Wave.TargetGateId.ToString());
				OutScheduledVehicles.Reset();
				return false;
			}

			if (OriginIdx == TargetIdx)
			{
				OutError = FString::Printf(TEXT("波次 #%d 的起点与目标出口相同（'%s'）。"), WaveIdx, *Wave.OriginGateId.ToString());
				OutScheduledVehicles.Reset();
				return false;
			}

			const float SafeStart = FMath::Max(0.0f, Wave.StartTimeSeconds);
			const float SafeInterval = FMath::Max(0.2f, Wave.IntervalSeconds);

			for (int32 ItemIdx = 0; ItemIdx < Wave.VehicleCount; ++ItemIdx)
			{
				FTrafficScheduledVehicle Entry;
				Entry.OriginGateId = Wave.OriginGateId;
				Entry.TargetGateId = Wave.TargetGateId;
				Entry.OriginGateIndex = OriginIdx;
				Entry.TargetGateIndex = TargetIdx;
				Entry.ScheduledSpawnTime = SafeStart + static_cast<float>(ItemIdx) * SafeInterval;
				Entry.WaveIndex = WaveIdx;
				Entry.IndexInWave = ItemIdx;
				Entry.BehaviorTagFlags = Wave.BehaviorTagFlags;

				if (Wave.VehicleTypeIndex >= 0)
				{
					const int32 ResolvedType = ResolveExplicitVehicleType(Wave.VehicleConfigAsset, Wave.VehicleTypeIndex);
					Entry.VehicleTypeIndex = VehicleTypeWeights.IsEmpty()
						? FMath::Max(0, ResolvedType)
						: FMath::Clamp(ResolvedType, 0, VehicleTypeWeights.Num() - 1);
				}
				else
				{
					Entry.VehicleTypeIndex = PickDeterministicVehicleType(
						VehicleTypeWeights, Schedule.RandomSeed, WaveIdx, ItemIdx);
				}

				OutScheduledVehicles.Add(MoveTemp(Entry));
			}
		}
	}

	if (OutScheduledVehicles.IsEmpty())
	{
		OutError = TEXT("展开后的关卡计划总车数为 0。");
		return false;
	}

	// 严格按逻辑时刻 -> 显式摆车优先 -> 主角优先 -> 波次序 -> 波次内序号排序，保障跨倍速/跨平台确定性
	OutScheduledVehicles.Sort([](const FTrafficScheduledVehicle& A, const FTrafficScheduledVehicle& B)
	{
		if (!FMath::IsNearlyEqual(A.ScheduledSpawnTime, B.ScheduledSpawnTime, 1e-4f))
		{
			return A.ScheduledSpawnTime < B.ScheduledSpawnTime;
		}
		const bool bAExplicit = (A.ExplicitPlacementIndex != INDEX_NONE);
		const bool bBExplicit = (B.ExplicitPlacementIndex != INDEX_NONE);
		if (bAExplicit != bBExplicit)
		{
			return bAExplicit;
		}
		if (bAExplicit && bBExplicit)
		{
			return A.ExplicitPlacementIndex < B.ExplicitPlacementIndex;
		}
		if (A.bIsPlayerHeroVehicle != B.bIsPlayerHeroVehicle)
		{
			return A.bIsPlayerHeroVehicle;
		}
		if (A.WaveIndex != B.WaveIndex)
		{
			return A.WaveIndex < B.WaveIndex;
		}
		return A.IndexInWave < B.IndexInWave;
	});

	for (int32 i = 0; i < OutScheduledVehicles.Num(); ++i)
	{
		OutScheduledVehicles[i].VehicleRunId = i + 1;
		// 显式摆车保留策划在编辑器里锁定的车漆色阶，波次车与旧主角按确定性公式生成
		if (OutScheduledVehicles[i].ExplicitPlacementIndex == INDEX_NONE)
		{
			if (OutScheduledVehicles[i].bIsPlayerHeroVehicle)
			{
				OutScheduledVehicles[i].PaintRandomFraction = FMath::Clamp(Schedule.HeroVehicle.HeroPaintFraction, 0.05f, 0.95f);
			}
			else
			{
				OutScheduledVehicles[i].PaintRandomFraction = TrafficVehicleVisualUtil::ComputeDeterministicPaintFraction(
					Schedule.RandomSeed,
					OutScheduledVehicles[i].VehicleRunId,
					OutScheduledVehicles[i].VehicleTypeIndex);
			}
		}
	}

	return true;
}
