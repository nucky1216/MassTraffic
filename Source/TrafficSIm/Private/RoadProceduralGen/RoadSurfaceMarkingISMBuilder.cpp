#include "RoadProceduralGen/RoadSurfaceMarkingISMBuilder.h"

#include "Components/InstancedStaticMeshComponent.h"
#include "Engine/CollisionProfile.h"
#include "Engine/StaticMesh.h"
#include "GameFramework/Actor.h"
#include "Materials/MaterialInterface.h"
#include "Misc/ScopeLock.h"
#include "ProfilingDebugging/CpuProfilerTrace.h"
#include "RoadProceduralGen/RoadGraphTopologyExtractor.h"
#include "ZGVisualize/ZoneGraphDrawActor.h"
#include "ZoneGraphData.h"

namespace
{
	UInstancedStaticMeshComponent* EnsureMarkingISM(
		AActor* Owner,
		USceneComponent* RootComp,
		TObjectPtr<UInstancedStaticMeshComponent>& SlotPtr,
		UStaticMesh* Mesh,
		UMaterialInterface* OverrideMat,
		const int32 NumCustomDataFloats,
		TArray<TObjectPtr<UActorComponent>>& InOutAllGeneratedComponents)
	{
		if (!Owner || !RootComp || !Mesh)
		{
			return nullptr;
		}

		UInstancedStaticMeshComponent* ISM = SlotPtr.Get();
		if (!IsValid(ISM))
		{
			ISM = NewObject<UInstancedStaticMeshComponent>(Owner, NAME_None, RF_Transient);
			ISM->SetMobility(EComponentMobility::Movable);
			ISM->SetupAttachment(RootComp);
			ISM->SetCastShadow(false);
			ISM->SetCollisionEnabled(ECollisionEnabled::NoCollision);
			ISM->SetCollisionProfileName(UCollisionProfile::NoCollision_ProfileName);
			ISM->NumCustomDataFloats = NumCustomDataFloats;
			Owner->AddInstanceComponent(ISM);
			ISM->RegisterComponent();
			SlotPtr = ISM;
			InOutAllGeneratedComponents.Add(ISM);
		}

		if (ISM->GetStaticMesh() != Mesh)
		{
			ISM->SetStaticMesh(Mesh);
		}
		if (OverrideMat && ISM->GetMaterial(0) != OverrideMat)
		{
			ISM->SetMaterial(0, OverrideMat);
		}
		ISM->NumCustomDataFloats = NumCustomDataFloats;
		return ISM;
	}

	void AddAtlasQuadInstance(
		UInstancedStaticMeshComponent* ISM,
		const FTransform& WorldTransform,
		const float AtlasIndex,
		const FLinearColor& Tint)
	{
		if (!ISM)
		{
			return;
		}
		const int32 InstIdx = ISM->AddInstance(WorldTransform, true);
		ISM->SetCustomData(InstIdx, { AtlasIndex, Tint.R, Tint.G, Tint.B }, false);
	}

	int32 ResolveAllowedTurnsForSlot(
		TConstArrayView<FZoneShapeSnapshot> Snapshots,
		const int32 PolySnapIdx,
		const int32 EntryId,
		const int32 SlotIndex,
		bool& bOutConfigured)
	{
		bOutConfigured = false;
		if (!Snapshots.IsValidIndex(PolySnapIdx))
		{
			return static_cast<int32>(EZoneLaneTurnFlags::Straight);
		}
		const FZoneShapeSnapshot& PolySnap = Snapshots[PolySnapIdx];
		if (!PolySnap.SlotTypes.IsValidIndex(EntryId))
		{
			return static_cast<int32>(EZoneLaneTurnFlags::Straight);
		}
		const TArray<FSlotInfor>& Slots = PolySnap.SlotTypes[EntryId].LaneSlots;
		if (!Slots.IsValidIndex(SlotIndex) || !Slots[SlotIndex].bIsConfigured)
		{
			return static_cast<int32>(EZoneLaneTurnFlags::Straight);
		}

		bOutConfigured = true;
		const FSlotInfor& SlotInfo = Slots[SlotIndex];
		return SlotInfo.AllowedTurns;
	}

	const FIntersectionPolygonTopology* FindIntersectionBySnapIdx(
		TConstArrayView<FIntersectionPolygonTopology> Intersections,
		const int32 PolySnapIdx)
	{
		for (const FIntersectionPolygonTopology& Poly : Intersections)
		{
			if (Poly.SnapshotIndex == PolySnapIdx)
			{
				return &Poly;
			}
		}
		return nullptr;
	}
}

void FRoadSurfaceMarkingISMSet::ClearAllInstances()
{
	auto ClearIfValid = [](const TObjectPtr<UInstancedStaticMeshComponent>& Comp)
	{
		if (IsValid(Comp.Get()))
		{
			Comp->ClearInstances();
		}
	};
	ClearIfValid(TurnArrowISM);
	ClearIfValid(LaneNumberISM);
	ClearIfValid(CrosswalkISM);
	ClearIfValid(BusLaneMarkISM);
	ClearIfValid(VariableSawtoothISM);
	ClearIfValid(WaitBoxDashISM);
	ClearIfValid(WaitBoxStopLineISM);
}

void FRoadSurfaceMarkingISMSet::ResetPointers()
{
	TurnArrowISM = nullptr;
	LaneNumberISM = nullptr;
	CrosswalkISM = nullptr;
	BusLaneMarkISM = nullptr;
	VariableSawtoothISM = nullptr;
	WaitBoxDashISM = nullptr;
	WaitBoxStopLineISM = nullptr;
}

void FRoadSurfaceMarkingISMBuilder::EnsureComponents(
	AActor* Owner,
	USceneComponent* RootComp,
	const URoadProceduralStyleDataAsset* Style,
	FRoadSurfaceMarkingISMSet& InOutSet,
	TArray<TObjectPtr<UActorComponent>>& InOutAllGeneratedComponents)
{
	if (!Style)
	{
		return;
	}

	EnsureMarkingISM(Owner, RootComp, InOutSet.TurnArrowISM, Style->SurfaceMarkings.TurnArrowQuad.Get(), Style->SurfaceMarkings.TurnArrowMaterial.Get(), 4, InOutAllGeneratedComponents);
	EnsureMarkingISM(Owner, RootComp, InOutSet.LaneNumberISM, Style->SurfaceMarkings.LaneNumberQuad.Get(), Style->SurfaceMarkings.LaneNumberMaterial.Get(), 4, InOutAllGeneratedComponents);
	EnsureMarkingISM(Owner, RootComp, InOutSet.CrosswalkISM, Style->SurfaceMarkings.CrosswalkBar.Get(), nullptr, 0, InOutAllGeneratedComponents);
	EnsureMarkingISM(Owner, RootComp, InOutSet.BusLaneMarkISM, Style->SurfaceMarkings.BusLaneMarkQuad.Get(), Style->SurfaceMarkings.SpecialMarksMaterial.Get(), 4, InOutAllGeneratedComponents);
	EnsureMarkingISM(Owner, RootComp, InOutSet.VariableSawtoothISM, Style->SurfaceMarkings.VariableLaneSawtooth_1m.Get(), nullptr, 0, InOutAllGeneratedComponents);
	EnsureMarkingISM(Owner, RootComp, InOutSet.WaitBoxDashISM, Style->SurfaceMarkings.WaitBoxDash_1m.Get(), nullptr, 0, InOutAllGeneratedComponents);
	EnsureMarkingISM(Owner, RootComp, InOutSet.WaitBoxStopLineISM, Style->SurfaceMarkings.WaitBoxStopLine.Get(), nullptr, 0, InOutAllGeneratedComponents);
}

void FRoadSurfaceMarkingISMBuilder::RebuildMarkings(
	TConstArrayView<FZoneShapeSnapshot> Snapshots,
	TConstArrayView<FRoadSegmentTopology> Segments,
	TConstArrayView<FIntersectionPolygonTopology> Intersections,
	const URoadProceduralStyleDataAsset* Style,
	const TMap<int32, FRoadSegmentSpecialMasks>& SpecialMasksBySplineSnap,
	const ERoadProceduralVisualMode VisualMode,
	const int32 SelectedPolyZoneIndex,
	const int32 SelectedEdgeIndex,
	const AZoneGraphDrawActor* LinkedDrawActor,
	const AZoneGraphData* TargetZoneGraphData,
	FRoadSurfaceMarkingISMSet& InOutSet,
	FRoadSurfaceMarkingStats& OutStats)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(RoadProcedural_RebuildSurfaceMarkings);

	OutStats = FRoadSurfaceMarkingStats();
	InOutSet.ClearAllInstances();

	if (!Style)
	{
		return;
	}

	const FRoadProceduralLayoutParams& Layout = Style->LayoutParams;
	const float ZOffsetCm = Layout.SurfaceMarkingZOffsetCm;
	const float StopSetbackM = Layout.StopLineSetbackCm * 0.01f;
	const FLinearColor NormalTint(1.0f, 1.0f, 0.96f, 1.0f);
	const FLinearColor SelectedTint(0.15f, 0.88f, 1.0f, 1.0f);
	const FLinearColor WarningTint(1.0f, 0.35f, 0.08f, 1.0f);

	for (const FRoadSegmentTopology& Seg : Segments)
	{
		if (Seg.Samples.Num() < 2 || Seg.TotalLengthM <= 1.0f)
		{
			continue;
		}

		const FRoadSegmentSpecialMasks* SpecialMasks = SpecialMasksBySplineSnap.Find(Seg.SnapshotIndex);
		const int32 BusBits = SpecialMasks ? SpecialMasks->BusLaneBits : 0;
		const int32 VarBits = SpecialMasks ? SpecialMasks->VariableLaneBits : 0;

		int32 BackwardCount = 0;
		for (const FRoadLaneSlotProjection& Proj : Seg.LaneProjections)
		{
			if (Proj.Direction == EZoneLaneDirection::Backward)
			{
				++BackwardCount;
			}
		}

		// 处理两端的进口方向与斑马线
		auto EmitApproachEndMarkings = [&](const bool bAtSegmentEnd)
		{
			const int32 PolySnapIdx = bAtSegmentEnd ? Seg.EndPolygonSnapIdx : Seg.StartPolygonSnapIdx;
			const int32 EntryId = bAtSegmentEnd ? Seg.EndEntryId : Seg.StartEntryId;
			if (PolySnapIdx == INDEX_NONE || EntryId == INDEX_NONE)
			{
				return;
			}

			const FIntersectionPolygonTopology* Poly = FindIntersectionBySnapIdx(Intersections, PolySnapIdx);
			const int32 PolyZoneIndex = Poly ? Poly->ZoneIndex : PolySnapIdx;
			const bool bIsSelectedEdge = (SelectedPolyZoneIndex != INDEX_NONE)
				&& (PolyZoneIndex == SelectedPolyZoneIndex)
				&& (EntryId == SelectedEdgeIndex);

			const float StopArcM = bAtSegmentEnd
				? FMath::Max(0.5f, Seg.TotalLengthM - StopSetbackM)
				: FMath::Min(Seg.TotalLengthM - 0.5f, StopSetbackM);
			const float SignAlongSpline = bAtSegmentEnd ? -1.0f : 1.0f;

			// 1. 斑马线（仅地面非高架路段）
			if (!Seg.bIsElevated && InOutSet.CrosswalkISM && Seg.TotalWidthCm >= 100.0f)
			{
				const float CrosswalkArcM = FMath::Clamp(
					bAtSegmentEnd ? (Seg.TotalLengthM - Layout.CrosswalkWidthCm * 0.005f - 0.25f)
					              : (Layout.CrosswalkWidthCm * 0.005f + 0.25f),
					0.25f,
					FMath::Max(0.25f, Seg.TotalLengthM - 0.25f));

				FVector CWPos, CWFwd, CWRight, CWUp;
				if (FRoadGraphTopologyExtractor::SampleSplineAtArcLengthM(Seg.Samples, CrosswalkArcM, CWPos, CWFwd, CWRight, CWUp))
				{
					const FQuat CWRot = FRotationMatrix::MakeFromXZ(CWFwd, CWUp).ToQuat();
					const float HalfSpan = Seg.TotalWidthCm * 0.5f - 45.0f;
					for (float OffsetY = -HalfSpan; OffsetY <= HalfSpan + 1.0f; OffsetY += 90.0f)
					{
						const FVector BarPos = CWPos + CWRight * OffsetY + CWUp * ZOffsetCm;
						InOutSet.CrosswalkISM->AddInstance(FTransform(CWRot, BarPos, FVector::OneVector), true);
						++OutStats.CrosswalkBarCount;
					}
				}
			}

			// 2. 进口道组合转向箭头 & 1-based 编号 & 可变锯齿线
			int32 BackwardCursor = 0;
			for (const FRoadLaneSlotProjection& Proj : Seg.LaneProjections)
			{
				const bool bMatchesEndDir = bAtSegmentEnd
					? (Proj.Direction == EZoneLaneDirection::Forward)
					: (Proj.Direction == EZoneLaneDirection::Backward);

				if (!bMatchesEndDir)
				{
					continue;
				}

				const int32 EntrySlotIndex = bAtSegmentEnd
					? Proj.SlotIndex
					: (BackwardCount - 1 - (BackwardCursor++));
				const int32 EntryDisplayIndex = bAtSegmentEnd
					? Proj.DisplayIndex
					: (BackwardCount - EntrySlotIndex);

				bool bConfigured = false;
				const int32 AllowedTurns = ResolveAllowedTurnsForSlot(Snapshots, PolySnapIdx, EntryId, EntrySlotIndex, bConfigured);

				int32 ConnectedTurns = 0;
				const bool bHasConnectedInfo = (LinkedDrawActor != nullptr)
					&& LinkedDrawActor->QuerySlotCandidateConnectedTurns(PolySnapIdx, EntryId, EntrySlotIndex, ConnectedTurns);

				FLinearColor ArrowTint = bIsSelectedEdge ? SelectedTint : NormalTint;
				if (bHasConnectedInfo && ((AllowedTurns & ~ConnectedTurns) != 0 || (AllowedTurns == 0 && ConnectedTurns == 0)))
				{
					ArrowTint = WarningTint;
					++OutStats.WarningTurnArrowCount;
				}

				const float CenterRightOffsetCm = (0.5f - Proj.VCenter) * Seg.TotalWidthCm;

				// 组合转向箭头（距停止线上游 3.5m，长路段加一组 11.5m）
				const float ArrowArcsM[2] = {
					StopArcM + SignAlongSpline * 3.5f,
					StopArcM + SignAlongSpline * 11.5f
				};
				const int32 NumArrows = (Seg.TotalLengthM > 22.0f) ? 2 : 1;
				for (int32 a = 0; a < NumArrows; ++a)
				{
					if (ArrowArcsM[a] <= 0.5f || ArrowArcsM[a] >= Seg.TotalLengthM - 0.5f)
					{
						continue;
					}
					FVector Pos, Fwd, Right, Up;
					if (FRoadGraphTopologyExtractor::SampleSplineAtArcLengthM(Seg.Samples, ArrowArcsM[a], Pos, Fwd, Right, Up))
					{
						const FVector TravelFwd = bAtSegmentEnd ? Fwd : -Fwd;
						const FQuat Rot = FRotationMatrix::MakeFromXZ(TravelFwd, Up).ToQuat();
						const FVector WorldPos = Pos + Right * CenterRightOffsetCm + Up * ZOffsetCm;
						AddAtlasQuadInstance(InOutSet.TurnArrowISM.Get(), FTransform(Rot, WorldPos, FVector::OneVector), static_cast<float>(AllowedTurns & 0xF), ArrowTint);
						++OutStats.TurnArrowCount;
					}
				}

				// 1-based 进口道编号（停止线上游 1.2m）
				const float NumArcM = StopArcM + SignAlongSpline * 1.2f;
				if (NumArcM > 0.3f && NumArcM < Seg.TotalLengthM - 0.3f)
				{
					FVector Pos, Fwd, Right, Up;
					if (FRoadGraphTopologyExtractor::SampleSplineAtArcLengthM(Seg.Samples, NumArcM, Pos, Fwd, Right, Up))
					{
						const FVector TravelFwd = bAtSegmentEnd ? Fwd : -Fwd;
						const FQuat Rot = FRotationMatrix::MakeFromXZ(TravelFwd, Up).ToQuat();
						const FVector WorldPos = Pos + Right * CenterRightOffsetCm + Up * (ZOffsetCm + 0.1f);
						const int32 AtlasDigitIdx = FMath::Clamp(EntryDisplayIndex - 1, 0, 7);
						AddAtlasQuadInstance(InOutSet.LaneNumberISM.Get(), FTransform(Rot, WorldPos, FVector::OneVector), static_cast<float>(AtlasDigitIdx), bIsSelectedEdge ? SelectedTint : FLinearColor::White);
						++OutStats.LaneNumberCount;
					}
				}

				// 可变导向车道 45 度锯齿标线（停止线上游 5m ~ 30m）
				const bool bIsVarLane = (Proj.ProfileLaneIndex >= 0 && Proj.ProfileLaneIndex < 30)
					&& ((VarBits & (1 << Proj.ProfileLaneIndex)) != 0);
				if (bIsVarLane && InOutSet.VariableSawtoothISM)
				{
					for (float DistFromStop = 5.0f; DistFromStop <= 30.0f; DistFromStop += 1.0f)
					{
						const float SawArcM = StopArcM + SignAlongSpline * DistFromStop;
						if (SawArcM <= 1.0f || SawArcM >= Seg.TotalLengthM - 1.0f)
						{
							break;
						}
						FVector Pos, Fwd, Right, Up;
						if (FRoadGraphTopologyExtractor::SampleSplineAtArcLengthM(Seg.Samples, SawArcM, Pos, Fwd, Right, Up))
						{
							const FVector TravelFwd = bAtSegmentEnd ? Fwd : -Fwd;
							const FQuat Rot = FRotationMatrix::MakeFromXZ(TravelFwd, Up).ToQuat();
							const FVector WorldPos = Pos + Right * CenterRightOffsetCm + Up * ZOffsetCm;
							InOutSet.VariableSawtoothISM->AddInstance(FTransform(Rot, WorldPos, FVector::OneVector), true);
							++OutStats.VariableSawtoothCount;
						}
					}
				}
			}
		};

		EmitApproachEndMarkings(true);
		EmitApproachEndMarkings(false);

		// 3. 公交专用道地面标识（路段中部每隔 25m）
		if (BusBits != 0 && InOutSet.BusLaneMarkISM)
		{
			for (const FRoadLaneSlotProjection& Proj : Seg.LaneProjections)
			{
				if (Proj.Direction == EZoneLaneDirection::None || Proj.ProfileLaneIndex < 0 || Proj.ProfileLaneIndex >= 30)
				{
					continue;
				}
				if ((BusBits & (1 << Proj.ProfileLaneIndex)) == 0)
				{
					continue;
				}

				const float CenterRightOffsetCm = (0.5f - Proj.VCenter) * Seg.TotalWidthCm;
				const float StartBusArc = FMath::Min(Seg.TotalLengthM * 0.5f, 12.0f);
				const float EndBusArc = FMath::Max(StartBusArc, Seg.TotalLengthM - 12.0f);
				for (float ArcM = StartBusArc; ArcM <= EndBusArc + 0.01f; ArcM += 25.0f)
				{
					FVector Pos, Fwd, Right, Up;
					if (FRoadGraphTopologyExtractor::SampleSplineAtArcLengthM(Seg.Samples, ArcM, Pos, Fwd, Right, Up))
					{
						const FVector TravelFwd = (Proj.Direction == EZoneLaneDirection::Forward) ? Fwd : -Fwd;
						const FQuat Rot = FRotationMatrix::MakeFromXZ(TravelFwd, Up).ToQuat();
						const FVector WorldPos = Pos + Right * CenterRightOffsetCm + Up * ZOffsetCm;
						AddAtlasQuadInstance(InOutSet.BusLaneMarkISM.Get(), FTransform(Rot, WorldPos, FVector::OneVector), 0.0f, NormalTint);
						++OutStats.BusLaneMarkCount;
					}
				}
			}
		}
	}

	// 4. 左转待行区（从 ZoneGraphStorage 精准反查左转转向路径前段，必须加局部 StorageLock）
	if (Layout.bEnableLeftTurnWaitBox && TargetZoneGraphData && (InOutSet.WaitBoxDashISM || InOutSet.WaitBoxStopLineISM))
	{
		TSet<int32> IntersectionZoneIndices;
		for (const FIntersectionPolygonTopology& Poly : Intersections)
		{
			if (Poly.ZoneIndex != INDEX_NONE)
			{
				IntersectionZoneIndices.Add(Poly.ZoneIndex);
			}
		}

		TMap<int64, TArray<FVector>> LeftTurnWaitPaths;
		{
			FScopeLock Lock(&TargetZoneGraphData->GetStorageLock());
			const FZoneGraphStorage& Storage = TargetZoneGraphData->GetStorage();

			for (const FZoneLaneData& Lane : Storage.Lanes)
			{
				if (Lane.TurnType != FZoneLaneSlotType::LeftTurn || !IntersectionZoneIndices.Contains(Lane.ZoneIndex))
				{
					continue;
				}
				const int32 NumPts = Lane.GetNumPoints();
				if (NumPts < 2 || !Storage.LanePointProgressions.IsValidIndex(Lane.GetLastPoint()))
				{
					continue;
				}

				const float TotalLaneLenCm = Storage.LanePointProgressions[Lane.GetLastPoint()];
				if (TotalLaneLenCm < 900.0f)
				{
					continue;
				}

				// 每个 (ZoneIndex, StartEntryId, SourceSlotIndex) 只保留第一条代表路径，防止多出口左转重复铺虚线
				const int64 Key = (static_cast<int64>(Lane.ZoneIndex) << 32)
					| (static_cast<int64>(Lane.StartEntryId) << 16)
					| static_cast<int64>(Lane.SourceSlotIndex);
				if (LeftTurnWaitPaths.Contains(Key))
				{
					continue;
				}

				TArray<FVector>& Pts = LeftTurnWaitPaths.Add(Key);
				Pts.Reserve(NumPts);
				for (int32 p = Lane.PointsBegin; p < Lane.PointsEnd; ++p)
				{
					if (Storage.LanePoints.IsValidIndex(p))
					{
						Pts.Add(Storage.LanePoints[p]);
					}
				}
			}
		}

		for (const TPair<int64, TArray<FVector>>& Pair : LeftTurnWaitPaths)
		{
			const TArray<FVector>& Pts = Pair.Value;
			if (Pts.Num() < 2)
			{
				continue;
			}

			TArray<FRoadSplineSample> PathSamples;
			float AccumCm = 0.0f;
			for (int32 i = 0; i < Pts.Num(); ++i)
			{
				if (i > 0)
				{
					AccumCm += FVector::Dist(Pts[i - 1], Pts[i]);
				}
				const FVector SegDir = (i + 1 < Pts.Num())
					? (Pts[i + 1] - Pts[i]).GetSafeNormal()
					: (Pts[i] - Pts[i - 1]).GetSafeNormal();
				FRoadSplineSample& Sample = PathSamples.AddDefaulted_GetRef();
				Sample.WorldPos = Pts[i];
				Sample.Forward = SegDir.IsNearlyZero() ? FVector::ForwardVector : SegDir;
				Sample.Up = FVector::UpVector;
				Sample.Right = FVector::CrossProduct(Sample.Up, Sample.Forward).GetSafeNormal();
				Sample.AccumDistM = AccumCm * 0.01f;
			}

			const float WaitEndM = FMath::Min(PathSamples.Last().AccumDistM * 0.42f, 12.0f);
			if (WaitEndM < 4.5f)
			{
				continue;
			}

			if (InOutSet.WaitBoxDashISM)
			{
				for (float ArcM = 2.0f; ArcM <= WaitEndM - 0.8f; ArcM += 1.4f)
				{
					FVector Pos, Fwd, Right, Up;
					if (FRoadGraphTopologyExtractor::SampleSplineAtArcLengthM(PathSamples, ArcM, Pos, Fwd, Right, Up))
					{
						const FQuat Rot = FRotationMatrix::MakeFromXZ(Fwd, Up).ToQuat();
						InOutSet.WaitBoxDashISM->AddInstance(FTransform(Rot, Pos - Right * 150.0f + Up * ZOffsetCm, FVector::OneVector), true);
						InOutSet.WaitBoxDashISM->AddInstance(FTransform(Rot, Pos + Right * 150.0f + Up * ZOffsetCm, FVector::OneVector), true);
						OutStats.WaitBoxDashCount += 2;
					}
				}
			}

			if (InOutSet.WaitBoxStopLineISM)
			{
				FVector StopPos, StopFwd, StopRight, StopUp;
				if (FRoadGraphTopologyExtractor::SampleSplineAtArcLengthM(PathSamples, WaitEndM, StopPos, StopFwd, StopRight, StopUp))
				{
					const FQuat Rot = FRotationMatrix::MakeFromXZ(StopFwd, StopUp).ToQuat();
					InOutSet.WaitBoxStopLineISM->AddInstance(FTransform(Rot, StopPos + StopUp * ZOffsetCm, FVector::OneVector), true);
					++OutStats.WaitBoxStopLineCount;
				}
			}
		}
	}

	UpdateVisualModeVisibility(InOutSet, VisualMode);
}

void FRoadSurfaceMarkingISMBuilder::UpdateVisualModeVisibility(
	FRoadSurfaceMarkingISMSet& InOutSet,
	const ERoadProceduralVisualMode VisualMode)
{
	if (IsValid(InOutSet.LaneNumberISM.Get()))
	{
		InOutSet.LaneNumberISM->SetVisibility(VisualMode == ERoadProceduralVisualMode::DraftEditing);
	}
}
