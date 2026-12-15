#include "RoadProceduralGen/CNRoadFacilityAssembler.h"

#include "Components/InstancedStaticMeshComponent.h"
#include "Engine/CollisionProfile.h"
#include "Engine/StaticMesh.h"
#include "GameFramework/Actor.h"
#include "HAL/IConsoleManager.h"
#include "Materials/MaterialInterface.h"
#include "ProfilingDebugging/CpuProfilerTrace.h"
#include "RoadProceduralGen/RoadBaseMeshBuilder.h"
#include "RoadProceduralGen/RoadGraphTopologyExtractor.h"
#include "TrafficLightSubsystem.h"

static TAutoConsoleVariable<int32> CVarCNGantryEnable(
	TEXT("r.Traffic.RoadProcedural.CNGantryEnable"),
	1,
	TEXT("中国悬臂门架/车道牌/电警总开关 (1=启用, 0=禁用)"),
	ECVF_Default);

static TAutoConsoleVariable<int32> CVarMedianFenceEnable(
	TEXT("r.Traffic.RoadProcedural.MedianFenceEnable"),
	1,
	TEXT("中央白蓝隔离护栏联动开关 (1=启用, 0=禁用)"),
	ECVF_Default);

static TAutoConsoleVariable<int32> CVarDebugSignalIndicator(
	TEXT("r.Traffic.RoadProcedural.DebugSignalIndicator"),
	0,
	TEXT("是否显示信号灯下方调试箭头牌（0=隐藏仅联动上方3D灯组，1=显示调试箭头牌）"),
	ECVF_Default);

namespace
{
	UInstancedStaticMeshComponent* EnsureFacilityISM(
		AActor* Owner,
		USceneComponent* RootComp,
		TObjectPtr<UInstancedStaticMeshComponent>& SlotPtr,
		UStaticMesh* Mesh,
		const int32 MaterialSlotIndex,
		UMaterialInterface* OverrideMat,
		const int32 NumCustomDataFloats,
		const bool bEnableCollision,
		const bool bCastShadow,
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
			ISM->SetCastShadow(bCastShadow);
			if (bEnableCollision)
			{
				ISM->SetCollisionEnabled(ECollisionEnabled::QueryOnly);
				ISM->SetCollisionProfileName(UCollisionProfile::BlockAll_ProfileName);
			}
			else
			{
				ISM->SetCollisionEnabled(ECollisionEnabled::NoCollision);
				ISM->SetCollisionProfileName(UCollisionProfile::NoCollision_ProfileName);
			}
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
		if (OverrideMat && MaterialSlotIndex >= 0 && ISM->GetMaterial(MaterialSlotIndex) != OverrideMat)
		{
			ISM->SetMaterial(MaterialSlotIndex, OverrideMat);
		}
		ISM->NumCustomDataFloats = NumCustomDataFloats;
		return ISM;
	}

	int32 GetSlotAllowedTurnsSafe(
		TConstArrayView<FZoneShapeSnapshot> Snapshots,
		const int32 PolySnapIdx,
		const int32 EntryId,
		const int32 SlotIndex)
	{
		if (!Snapshots.IsValidIndex(PolySnapIdx))
		{
			return static_cast<int32>(EZoneLaneTurnFlags::Straight);
		}
		const FZoneShapeSnapshot& PolySnap = Snapshots[PolySnapIdx];
		if (!PolySnap.SlotTypes.IsValidIndex(EntryId))
		{
			return static_cast<int32>(EZoneLaneTurnFlags::Straight);
		}
		const TArray<FSlotInfor>& LaneSlots = PolySnap.SlotTypes[EntryId].LaneSlots;
		if (LaneSlots.IsValidIndex(SlotIndex) && LaneSlots[SlotIndex].bIsConfigured)
		{
			return LaneSlots[SlotIndex].AllowedTurns;
		}
		return static_cast<int32>(EZoneLaneTurnFlags::Straight);
	}

	const FIntersectionPolygonTopology* FindPolyBySnap(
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

	/** 修正横排三联灯材质槽顺序以对齐 GB 14886-2016：司机视角由左至右严格为 红 → 黄 → 绿。 */
	void ApplyGBHorizontalLensSlotOrder(UInstancedStaticMeshComponent* HeadISM)
	{
		if (!IsValid(HeadISM) || !HeadISM->GetStaticMesh())
		{
			return;
		}
		const TArray<FStaticMaterial>& StaticMats = HeadISM->GetStaticMesh()->GetStaticMaterials();
		int32 GreenSlotIdx = INDEX_NONE;
		int32 RedSlotIdx = INDEX_NONE;
		UMaterialInterface* OrigGreenMat = nullptr;
		UMaterialInterface* OrigRedMat = nullptr;

		for (int32 SlotIdx = 0; SlotIdx < StaticMats.Num(); ++SlotIdx)
		{
			const FStaticMaterial& Slot = StaticMats[SlotIdx];
			const FString SlotStr = Slot.MaterialSlotName.ToString();
			const FString MatStr = Slot.MaterialInterface ? Slot.MaterialInterface->GetName() : FString();
			if (SlotStr.Contains(TEXT("M_TL_Lens_Green")) || MatStr.Contains(TEXT("M_TL_Lens_Green")))
			{
				GreenSlotIdx = SlotIdx;
				OrigGreenMat = Slot.MaterialInterface;
			}
			else if (SlotStr.Contains(TEXT("M_TL_Lens_Red")) || MatStr.Contains(TEXT("M_TL_Lens_Red")))
			{
				RedSlotIdx = SlotIdx;
				OrigRedMat = Slot.MaterialInterface;
			}
		}

		if (GreenSlotIdx != INDEX_NONE && RedSlotIdx != INDEX_NONE && OrigGreenMat && OrigRedMat)
		{
			if (HeadISM->GetMaterial(GreenSlotIdx) != OrigRedMat)
			{
				HeadISM->SetMaterial(GreenSlotIdx, OrigRedMat);
			}
			if (HeadISM->GetMaterial(RedSlotIdx) != OrigGreenMat)
			{
				HeadISM->SetMaterial(RedSlotIdx, OrigGreenMat);
			}
		}
	}
}

void FCNRoadFacilityISMSet::ClearAllInstances()
{
	auto ClearIfValid = [](const TObjectPtr<UInstancedStaticMeshComponent>& Comp)
	{
		if (IsValid(Comp.Get()))
		{
			Comp->ClearInstances();
		}
	};
	ClearIfValid(MedianFenceISM);
	ClearIfValid(MedianFenceEndCapISM);
	ClearIfValid(GantryPostISM);
	ClearIfValid(GantryCrossbeamISM);
	ClearIfValid(LaneSignStaticISM);
	ClearIfValid(LaneSignVariableLEDISM);
	ClearIfValid(CameraEnforcementISM);
	ClearIfValid(CameraStrobeISM);
	ClearIfValid(CameraDomePTZISM);
	ClearIfValid(SignalCantileverPoleISM);
	ClearIfValid(SignalAuxPoleISM);
	ClearIfValid(SignalVehHeadISM);
	ClearIfValid(SignalVehHeadVertISM);
	ClearIfValid(SignalCountdownISM);
	ClearIfValid(SignalPedHeadISM);
	ClearIfValid(SignalLensIndicatorISM);
	ClearIfValid(RoadsideSignPoleISM);
	ClearIfValid(RoadsideSignCircleISM);
	ClearIfValid(RoadsideSignRectISM);
}

void FCNRoadFacilityISMSet::ResetPointers()
{
	MedianFenceISM = nullptr;
	MedianFenceEndCapISM = nullptr;
	GantryPostISM = nullptr;
	GantryCrossbeamISM = nullptr;
	LaneSignStaticISM = nullptr;
	LaneSignVariableLEDISM = nullptr;
	CameraEnforcementISM = nullptr;
	CameraStrobeISM = nullptr;
	CameraDomePTZISM = nullptr;
	SignalCantileverPoleISM = nullptr;
	SignalAuxPoleISM = nullptr;
	SignalVehHeadISM = nullptr;
	SignalVehHeadVertISM = nullptr;
	SignalCountdownISM = nullptr;
	SignalPedHeadISM = nullptr;
	SignalLensIndicatorISM = nullptr;
	RoadsideSignPoleISM = nullptr;
	RoadsideSignCircleISM = nullptr;
	RoadsideSignRectISM = nullptr;
}

void FCNRoadFacilityAssembler::EnsureComponents(
	AActor* Owner,
	USceneComponent* RootComp,
	const URoadProceduralStyleDataAsset* Style,
	FCNRoadFacilityISMSet& InOutSet,
	TArray<TObjectPtr<UActorComponent>>& InOutAllGeneratedComponents)
{
	if (!Style)
	{
		return;
	}

	const FCNGantryAndFacilityStyle& Fac = Style->CNFacilities;

	EnsureFacilityISM(Owner, RootComp, InOutSet.MedianFenceISM, Fac.MedianFence_2m.Get(), -1, nullptr, 0, true, true, InOutAllGeneratedComponents);
	EnsureFacilityISM(Owner, RootComp, InOutSet.MedianFenceEndCapISM, Fac.MedianFence_EndCap.Get(), -1, nullptr, 0, true, true, InOutAllGeneratedComponents);
	EnsureFacilityISM(Owner, RootComp, InOutSet.GantryPostISM, Fac.GantryPost_6m5.Get(), -1, nullptr, 0, true, true, InOutAllGeneratedComponents);
	EnsureFacilityISM(Owner, RootComp, InOutSet.GantryCrossbeamISM, Fac.GantryCrossbeam_3m5.Get(), -1, nullptr, 0, false, true, InOutAllGeneratedComponents);

	// 车道牌: Material Slot 1 是 Atlas 面片，Slot 0 是背面铝板/LED箱体
	EnsureFacilityISM(Owner, RootComp, InOutSet.LaneSignStaticISM, Fac.LaneSign_Static.Get(), 1, Fac.OverheadLaneSignMaterial.Get(), 4, false, false, InOutAllGeneratedComponents);
	EnsureFacilityISM(Owner, RootComp, InOutSet.LaneSignVariableLEDISM, Fac.LaneSign_VariableLED.Get(), 1, Fac.VariableLaneLEDMaterial.Get(), 4, false, false, InOutAllGeneratedComponents);

	// 电警三件套强制 NoCollision & 无阴影
	EnsureFacilityISM(Owner, RootComp, InOutSet.CameraEnforcementISM, Fac.Camera_Enforcement.Get(), -1, nullptr, 0, false, false, InOutAllGeneratedComponents);
	EnsureFacilityISM(Owner, RootComp, InOutSet.CameraStrobeISM, Fac.Camera_StrobeLight.Get(), -1, nullptr, 0, false, false, InOutAllGeneratedComponents);
	EnsureFacilityISM(Owner, RootComp, InOutSet.CameraDomePTZISM, Fac.Camera_DomePTZ.Get(), -1, nullptr, 0, false, false, InOutAllGeneratedComponents);

	// 信号灯与自发光灯盘图集指示器（NoCollision & 无阴影；主灯组与倒计时屏均配 4 个 CustomData 槽位）
	UStaticMesh* VertHeadMesh = Fac.SignalVehHead_Vert3.Get()
		? Fac.SignalVehHead_Vert3.Get()
		: LoadObject<UStaticMesh>(nullptr, TEXT("/Game/Blender2UE/TrafficLightKit/Meshes/SM_TL_CN_Head_Vertical3.SM_TL_CN_Head_Vertical3"));
	UStaticMesh* CountdownBoxMesh = Fac.SignalCountdownBox.Get()
		? Fac.SignalCountdownBox.Get()
		: LoadObject<UStaticMesh>(nullptr, TEXT("/Game/Blender2UE/TrafficLightKit/Meshes/SM_TL_CN_CountdownBox.SM_TL_CN_CountdownBox"));

	EnsureFacilityISM(Owner, RootComp, InOutSet.SignalCantileverPoleISM, Fac.SignalCantileverPole_6m.Get(), -1, nullptr, 0, true, true, InOutAllGeneratedComponents);
	EnsureFacilityISM(Owner, RootComp, InOutSet.SignalAuxPoleISM, Fac.SignalAuxPole_3m5.Get(), -1, nullptr, 0, true, true, InOutAllGeneratedComponents);
	EnsureFacilityISM(Owner, RootComp, InOutSet.SignalVehHeadISM, Fac.SignalVehHead_Horiz3.Get(), -1, nullptr, 4, false, false, InOutAllGeneratedComponents);
	ApplyGBHorizontalLensSlotOrder(InOutSet.SignalVehHeadISM.Get());
	EnsureFacilityISM(Owner, RootComp, InOutSet.SignalVehHeadVertISM, VertHeadMesh, -1, nullptr, 4, false, false, InOutAllGeneratedComponents);
	EnsureFacilityISM(Owner, RootComp, InOutSet.SignalCountdownISM, CountdownBoxMesh, -1, nullptr, 4, false, false, InOutAllGeneratedComponents);
	EnsureFacilityISM(Owner, RootComp, InOutSet.SignalPedHeadISM, Fac.SignalPedHead_Vert2.Get(), -1, nullptr, 4, false, false, InOutAllGeneratedComponents);
	EnsureFacilityISM(Owner, RootComp, InOutSet.SignalLensIndicatorISM, Style->SurfaceMarkings.LaneNumberQuad.Get(), 0, Fac.SignalLensMaterial.Get(), 4, false, false, InOutAllGeneratedComponents);
	UpdateDebugSignalIndicatorVisibility(InOutSet, false);

	// 路侧标志牌: Material Slot 0 是正面 Atlas 面片
	EnsureFacilityISM(Owner, RootComp, InOutSet.RoadsideSignPoleISM, Fac.RoadsideSignPole_2m8.Get(), -1, nullptr, 0, true, true, InOutAllGeneratedComponents);
	EnsureFacilityISM(Owner, RootComp, InOutSet.RoadsideSignCircleISM, Fac.RoadsideSignPlate_Circle.Get(), 0, Fac.TrafficSignsCNMaterial.Get(), 4, false, false, InOutAllGeneratedComponents);
	EnsureFacilityISM(Owner, RootComp, InOutSet.RoadsideSignRectISM, Fac.RoadsideSignPlate_Rect.Get(), 0, Fac.TrafficSignsCNMaterial.Get(), 4, false, false, InOutAllGeneratedComponents);
}

void FCNRoadFacilityAssembler::RebuildFacilities(
	TConstArrayView<FZoneShapeSnapshot> Snapshots,
	TConstArrayView<FRoadSegmentTopology> Segments,
	TConstArrayView<FIntersectionPolygonTopology> Intersections,
	const URoadProceduralStyleDataAsset* Style,
	const TMap<int32, FRoadSegmentSpecialMasks>& SpecialMasksBySplineSnap,
	FCNRoadFacilityISMSet& InOutSet,
	FCNRoadFacilityStats& OutStats,
	TArray<FProceduralSignalHeadBinding>& OutSignalBindings,
	TArray<FProceduralSignalCountdownBinding>* OutCountdownBindings,
	const int32 LayoutSeed)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(RoadProcedural_RebuildCNGantryFacilities);

	OutStats = FCNRoadFacilityStats();
	OutSignalBindings.Reset();
	if (OutCountdownBindings)
	{
		OutCountdownBindings->Reset();
	}
	InOutSet.ClearAllInstances();

	if (!Style)
	{
		return;
	}

	const FRoadProceduralLayoutParams& Layout = Style->LayoutParams;
	const bool bAllowMedianFence = (CVarMedianFenceEnable.GetValueOnGameThread() != 0);
	const bool bAllowGantry = (CVarCNGantryEnable.GetValueOnGameThread() != 0);
	const float CantileverPoleOutwardSign = FRoadBaseMeshBuilder::DetectSideProfileOutwardSign(Style->CNFacilities.SignalCantileverPole_6m.Get());
	const float GantryClearanceCm = Layout.GantryBeamCenterHeightCm - 85.0f;
	float RecordedMinClearance = MAX_flt;

	for (const FRoadSegmentTopology& Seg : Segments)
	{
		if (Seg.Samples.Num() < 2 || Seg.TotalLengthM <= 2.0f)
		{
			continue;
		}

		const FRoadSegmentSpecialMasks* SpecialMasks = SpecialMasksBySplineSnap.Find(Seg.SnapshotIndex);
		const int32 BusBits = SpecialMasks ? SpecialMasks->BusLaneBits : 0;
		const int32 VarBits = SpecialMasks ? SpecialMasks->VariableLaneBits : 0;

		// 1. 中央白蓝隔离护栏（仅双向地面道路 && DividerVMin >= 0；单行道自动撤除）
		if (bAllowMedianFence && !Seg.bIsElevated && Seg.DividerVMin >= 0.0f
			&& (Seg.bHasMedianFence || Layout.bGlobalEnableMedianFence)
			&& InOutSet.MedianFenceISM)
		{
			const float DividerCenterV = 0.5f * (Seg.DividerVMin + Seg.DividerVMax);
			const float DividerRightOffsetCm = (0.5f - DividerCenterV) * Seg.TotalWidthCm;
			const float StartClearM = (Seg.StartPolygonSnapIdx != INDEX_NONE)
				? (Layout.StopLineSetbackCm + Layout.CrosswalkWidthCm + 150.0f) * 0.01f
				: 1.5f;
			const float EndClearM = (Seg.EndPolygonSnapIdx != INDEX_NONE)
				? (Layout.StopLineSetbackCm + Layout.CrosswalkWidthCm + 150.0f) * 0.01f
				: 1.5f;

			const float FenceBeginM = StartClearM;
			const float FenceEndM = Seg.TotalLengthM - EndClearM;
			if (FenceEndM - FenceBeginM >= 2.0f)
			{
				for (float ArcM = FenceBeginM + 1.0f; ArcM <= FenceEndM - 1.0f + 0.01f; ArcM += 2.0f)
				{
					FVector Pos, Fwd, Right, Up;
					if (FRoadGraphTopologyExtractor::SampleSplineAtArcLengthM(Seg.Samples, ArcM, Pos, Fwd, Right, Up))
					{
						const FQuat Rot = FRotationMatrix::MakeFromXZ(Fwd, Up).ToQuat();
						InOutSet.MedianFenceISM->AddInstance(FTransform(Rot, Pos + Right * DividerRightOffsetCm, FVector::OneVector), true);
						++OutStats.MedianFenceCount;
					}
				}

				if (InOutSet.MedianFenceEndCapISM)
				{
					FVector SPos, SFwd, SRight, SUp;
					if (FRoadGraphTopologyExtractor::SampleSplineAtArcLengthM(Seg.Samples, FenceBeginM, SPos, SFwd, SRight, SUp))
					{
						InOutSet.MedianFenceEndCapISM->AddInstance(
							FTransform(FRotationMatrix::MakeFromXZ(SFwd, SUp).ToQuat(), SPos + SRight * DividerRightOffsetCm, FVector::OneVector), true);
						++OutStats.MedianFenceEndCapCount;
					}
					FVector EPos, EFwd, ERight, EUp;
					if (FRoadGraphTopologyExtractor::SampleSplineAtArcLengthM(Seg.Samples, FenceEndM, EPos, EFwd, ERight, EUp))
					{
						InOutSet.MedianFenceEndCapISM->AddInstance(
							FTransform(FRotationMatrix::MakeFromXZ(-EFwd, EUp).ToQuat(), EPos + ERight * DividerRightOffsetCm, FVector::OneVector), true);
						++OutStats.MedianFenceEndCapCount;
					}
				}
			}
		}

		// 2. 3.5m 模组化龙门架 + 静态/LED 原位互换 + 电警三件套
		if (bAllowGantry && !Seg.bIsElevated && (Seg.bHasCNGantry || Layout.bGlobalEnableCNGantry) && Seg.TotalWidthCm >= 300.0f)
		{
			int32 ForwardCount = 0;
			int32 BackwardCount = 0;
			for (const FRoadLaneSlotProjection& Proj : Seg.LaneProjections)
			{
				if (Proj.Direction == EZoneLaneDirection::Forward) ++ForwardCount;
				else if (Proj.Direction == EZoneLaneDirection::Backward) ++BackwardCount;
			}

			auto TryBuildGantryForApproach = [&](const bool bAtSegmentEnd)
			{
				const int32 PolySnapIdx = bAtSegmentEnd ? Seg.EndPolygonSnapIdx : Seg.StartPolygonSnapIdx;
				const int32 EntryId = bAtSegmentEnd ? Seg.EndEntryId : Seg.StartEntryId;
				const int32 ApproachCount = bAtSegmentEnd ? ForwardCount : BackwardCount;
				if (PolySnapIdx == INDEX_NONE || EntryId == INDEX_NONE || ApproachCount < Layout.MinForwardLanesForGantry)
				{
					return;
				}

				const float MinRequiredM = (Layout.StopLineSetbackCm * 0.01f) + 6.0f;
				if (Seg.TotalLengthM < MinRequiredM)
				{
					return;
				}

				const float DesiredFromEndM = (Layout.StopLineSetbackCm + Layout.GantryUpstreamFromStopCm) * 0.01f;
				const float MaxSafeM = Seg.TotalLengthM - (Layout.StopLineSetbackCm * 0.01f) - 2.0f;
				const float TargetArcM = bAtSegmentEnd
					? FMath::Clamp(Seg.TotalLengthM - DesiredFromEndM, 3.0f, MaxSafeM)
					: FMath::Clamp(DesiredFromEndM, (Layout.StopLineSetbackCm * 0.01f) + 2.0f, Seg.TotalLengthM - 3.0f);

				FVector CenterPos, Fwd, Right, Up;
				if (!FRoadGraphTopologyExtractor::SampleSplineAtArcLengthM(Seg.Samples, TargetArcM, CenterPos, Fwd, Right, Up))
				{
					return;
				}

				// 面向来车 (-X 朝向来车方向 -> +X = TravelFwd)
				const FVector TravelFwd = bAtSegmentEnd ? Fwd : -Fwd;
				const FVector TravelRight = FVector::CrossProduct(Up, TravelFwd).GetSafeNormal();
				const FQuat TravelRot = FRotationMatrix::MakeFromXZ(TravelFwd, Up).ToQuat();
				const float BeamZ = CenterPos.Z + Layout.GantryBeamCenterHeightCm;

				// 模组横梁跨度 (N x 350cm) & 双侧 6.5m 立柱
				const int32 BeamCount = FMath::Max(1, FMath::RoundToInt(Seg.TotalWidthCm / 350.0f));
				const float SpanWidthCm = static_cast<float>(BeamCount) * 350.0f;

				if (InOutSet.GantryCrossbeamISM)
				{
					for (int32 b = 0; b < BeamCount; ++b)
					{
						const float BeamRightOffset = -(SpanWidthCm * 0.5f) + 175.0f + static_cast<float>(b) * 350.0f;
						const FVector BeamPos = FVector(CenterPos.X, CenterPos.Y, BeamZ) + Right * BeamRightOffset;
						InOutSet.GantryCrossbeamISM->AddInstance(FTransform(TravelRot, BeamPos, FVector::OneVector), true);
						++OutStats.GantryCrossbeamCount;
					}
				}

				if (InOutSet.GantryPostISM)
				{
					const float PostOutOffset = SpanWidthCm * 0.5f + 16.0f;
					InOutSet.GantryPostISM->AddInstance(FTransform(TravelRot, CenterPos - Right * PostOutOffset, FVector::OneVector), true);
					InOutSet.GantryPostISM->AddInstance(FTransform(TravelRot, CenterPos + Right * PostOutOffset, FVector::OneVector), true);
					OutStats.GantryPostCount += 2;
				}

				if (InOutSet.CameraDomePTZISM)
				{
					InOutSet.CameraDomePTZISM->AddInstance(
						FTransform(TravelRot, FVector(CenterPos.X, CenterPos.Y, BeamZ), FVector::OneVector), true);
					++OutStats.DomePTZCount;
				}

				// 逐条进口道挂牌（静态蓝牌 vs 可变 LED 屏原位 Pivot=(0,0,0) 互换）& 卡口电警
				int32 BackwardCursor = 0;
				int32 LaneVisualIndex = 0;
				for (const FRoadLaneSlotProjection& Proj : Seg.LaneProjections)
				{
					const bool bIsApproach = bAtSegmentEnd
						? (Proj.Direction == EZoneLaneDirection::Forward)
						: (Proj.Direction == EZoneLaneDirection::Backward);
					if (!bIsApproach)
					{
						continue;
					}

					const int32 EntrySlotIdx = bAtSegmentEnd
						? Proj.SlotIndex
						: (BackwardCount - 1 - (BackwardCursor++));
					const int32 AllowedTurns = GetSlotAllowedTurnsSafe(Snapshots, PolySnapIdx, EntryId, EntrySlotIdx);
					const bool bIsBus = (Proj.ProfileLaneIndex >= 0 && Proj.ProfileLaneIndex < 30) && ((BusBits & (1 << Proj.ProfileLaneIndex)) != 0);
					const bool bIsVar = (Proj.ProfileLaneIndex >= 0 && Proj.ProfileLaneIndex < 30) && ((VarBits & (1 << Proj.ProfileLaneIndex)) != 0);

					const float LaneRightOffsetCm = (0.5f - Proj.VCenter) * Seg.TotalWidthCm;
					const FVector MountWorldPos = FVector(CenterPos.X, CenterPos.Y, BeamZ) + Right * LaneRightOffsetCm;

					if (bIsVar && InOutSet.LaneSignVariableLEDISM)
					{
						const int32 LedIdx = InOutSet.LaneSignVariableLEDISM->AddInstance(FTransform(TravelRot, MountWorldPos, FVector::OneVector), true);
						const int32 LedAtlasSlot = MapTurnMaskToVariableLEDIndex(AllowedTurns, bIsBus);
						InOutSet.LaneSignVariableLEDISM->SetCustomData(LedIdx, { static_cast<float>(LedAtlasSlot), 1.0f, 1.0f, 1.0f }, false);
						++OutStats.VariableLEDSignCount;
					}
					else if (InOutSet.LaneSignStaticISM)
					{
						const int32 StaticIdx = InOutSet.LaneSignStaticISM->AddInstance(FTransform(TravelRot, MountWorldPos, FVector::OneVector), true);
						InOutSet.LaneSignStaticISM->SetCustomData(StaticIdx, { static_cast<float>(AllowedTurns & 0xF), 1.0f, 1.0f, 1.0f }, false);
						++OutStats.StaticLaneSignCount;
					}

					// 每道配电警抓拍 + 每两道配频闪补光灯（旁侧偏移避让牌板中心）
					if (InOutSet.CameraEnforcementISM)
					{
						InOutSet.CameraEnforcementISM->AddInstance(
							FTransform(TravelRot, MountWorldPos + TravelRight * 62.0f, FVector::OneVector), true);
						++OutStats.EnforcementCameraCount;
					}
					if ((LaneVisualIndex % 2 == 0) && InOutSet.CameraStrobeISM)
					{
						InOutSet.CameraStrobeISM->AddInstance(
							FTransform(TravelRot, MountWorldPos - TravelRight * 62.0f, FVector::OneVector), true);
						++OutStats.StrobeLightCount;
					}

					++LaneVisualIndex;
				}

				++OutStats.GantryGroupCount;
				RecordedMinClearance = FMath::Min(RecordedMinClearance, GantryClearanceCm);
			};

			TryBuildGantryForApproach(true);
			TryBuildGantryForApproach(false);
		}
	}

	OutStats.MinGantryClearanceCm = (OutStats.GantryGroupCount > 0) ? RecordedMinClearance : 0.0f;

	// 3. 每个路口边的国标信号灯 + 单行/禁转路侧标志牌联动
	for (const FIntersectionPolygonTopology& Poly : Intersections)
	{
		const bool bUseVerticalForPoly = ResolveIntersectionUsesVerticalHeads(Style, LayoutSeed, Poly.ZoneIndex);
		UInstancedStaticMeshComponent* PolyHeadISM = (bUseVerticalForPoly && IsValid(InOutSet.SignalVehHeadVertISM.Get()))
			? InOutSet.SignalVehHeadVertISM.Get()
			: InOutSet.SignalVehHeadISM.Get();
		const bool bUsingVerticalISM = (PolyHeadISM == InOutSet.SignalVehHeadVertISM.Get()) && bUseVerticalForPoly;

		for (const FIntersectionEdgeAnchor& Edge : Poly.Edges)
		{
			if (Edge.TotalWidthCm <= KINDA_SMALL_NUMBER)
			{
				continue;
			}

			int32 ForwardCount = 0;
			int32 BackwardCount = 0;
			int32 CombinedAllowedTurns = 0;

			for (const FRoadLaneSlotProjection& Proj : Edge.LaneProjections)
			{
				if (Proj.Direction == EZoneLaneDirection::Forward)
				{
					++ForwardCount;
					CombinedAllowedTurns |= GetSlotAllowedTurnsSafe(Snapshots, Poly.SnapshotIndex, Edge.EntryId, Proj.SlotIndex);
				}
				else if (Proj.Direction == EZoneLaneDirection::Backward)
				{
					++BackwardCount;
				}
			}

			const float HalfW = Edge.TotalWidthCm * 0.5f;
			// 面向来车视角，Edge.IntoPolyForward 即车流行进方向 TravelForward
			const FVector TravelFwd = Edge.IntoPolyForward;
			const FVector TravelRight = Edge.RightDir;
			const FVector Up = Edge.UpDir;

			// A) 国标悬臂信号灯（GB 14886-2016：设于对向出口右侧、正对来车；按允许转向组合 1~3 组灯箱）+ 辅助柱式人行信号灯
			if (Layout.bEnableTrafficLights && ForwardCount > 0 && InOutSet.SignalCantileverPoleISM)
			{
				const FIntersectionEdgeAnchor* OppositeEdge = nullptr;
				float BestOppositeDot = -0.5f;
				for (const FIntersectionEdgeAnchor& CandidateEdge : Poly.Edges)
				{
					if (CandidateEdge.EntryId == Edge.EntryId)
					{
						continue;
					}
					const float DirDot = FVector::DotProduct(TravelFwd, CandidateEdge.IntoPolyForward);
					if (DirDot < BestOppositeDot)
					{
						BestOppositeDot = DirDot;
						OppositeEdge = &CandidateEdge;
					}
				}

				FVector PolePos = FVector::ZeroVector;
				FVector AuxPos = FVector::ZeroVector;
				if (OppositeEdge)
				{
					const float OppHalfW = OppositeEdge->TotalWidthCm * 0.5f;
					PolePos = OppositeEdge->CenterPos + TravelRight * (OppHalfW + 70.0f) + TravelFwd * 130.0f;
					AuxPos = OppositeEdge->CenterPos - TravelRight * (OppHalfW + 70.0f) + TravelFwd * 40.0f;
				}
				else
				{
					float MaxFwdDist = 1400.0f;
					if (Poly.BoundaryPolygonWorld.Num() > 0)
					{
						float ComputedMax = -MAX_flt;
						for (const FVector& PolyPt : Poly.BoundaryPolygonWorld)
						{
							ComputedMax = FMath::Max(ComputedMax, FVector::DotProduct(PolyPt - Edge.CenterPos, TravelFwd));
						}
						if (ComputedMax > 200.0f)
						{
							MaxFwdDist = ComputedMax;
						}
					}
					PolePos = Edge.CenterPos + TravelFwd * (MaxFwdDist + 130.0f) + TravelRight * (HalfW + 70.0f);
					AuxPos = Edge.CenterPos + TravelFwd * (MaxFwdDist + 40.0f) - TravelRight * (HalfW + 70.0f);
				}

				// 悬臂沿本地 Y，需让本地 Y 朝向 -TravelRight（伸向对向出口道路中心）
				const FVector TargetArmWorldDir = -TravelRight * CantileverPoleOutwardSign;
				const FVector PoleX = FVector::CrossProduct(TargetArmWorldDir, Up).GetSafeNormal();
				const FQuat PoleRot = FRotationMatrix::MakeFromXY(PoleX, TargetArmWorldDir).ToQuat();
				InOutSet.SignalCantileverPoleISM->AddInstance(FTransform(PoleRot, PolePos, FVector::OneVector), true);
				++OutStats.SignalPoleCount;

				if (PolyHeadISM)
				{
					const FQuat HeadRot = FRotationMatrix::MakeFromXZ(TravelFwd, Up).ToQuat();
					// 自发光灯盘面片（+X=Up, +Z=-TravelFwd 朝向来车）置于车行灯箱正下方，避免遮挡上方 3D 三色物理灯盘
					const FQuat LensRot = FRotationMatrix::MakeFromXZ(Up, -TravelFwd).ToQuat();
					const FVector LensScale(0.24f, 0.24f, 1.0f);
					const float DebugLensZOffset = bUsingVerticalISM ? -84.0f : -44.0f;

					TArray<TPair<ETurnType, EProceduralSignalHeadSymbol>> HeadSpecs;
					BuildSignalHeadSpecsForAllowedTurns(CombinedAllowedTurns, HeadSpecs);

					TArray<float, TInlineAllocator<3>> HeadOffsetsCm;
					float CountdownOffsetCm = 165.0f;
					if (bUsingVerticalISM)
					{
						if (HeadSpecs.Num() == 1)
						{
							HeadOffsetsCm = { 300.0f };
							CountdownOffsetCm = 210.0f;
						}
						else if (HeadSpecs.Num() == 2)
						{
							HeadOffsetsCm = { 350.0f, 275.0f };
							CountdownOffsetCm = 185.0f;
						}
						else
						{
							HeadOffsetsCm = { 390.0f, 315.0f, 240.0f };
							CountdownOffsetCm = 150.0f;
						}
					}
					else
					{
						if (HeadSpecs.Num() == 1)
						{
							HeadOffsetsCm = { 320.0f };
							CountdownOffsetCm = 165.0f;
						}
						else if (HeadSpecs.Num() == 2)
						{
							HeadOffsetsCm = { 420.0f, 275.0f };
							CountdownOffsetCm = 145.0f;
						}
						else
						{
							HeadOffsetsCm = { 475.0f, 340.0f, 205.0f };
							CountdownOffsetCm = 95.0f;
						}
					}

					auto EmitSignalHeadAndLens = [&](
						const FVector& HeadPos,
						const ETurnType TurnType,
						const EProceduralSignalHeadSymbol HeadSymbol)
					{
						const int32 HeadIdx = PolyHeadISM->AddInstance(FTransform(HeadRot, HeadPos, FVector::OneVector), true);
						++OutStats.SignalHeadCount;

						EProceduralSignalVisualState InitialPreviewState = EProceduralSignalVisualState::GreenFull;
						if (TurnType == ETurnType::LeftTurn)
						{
							InitialPreviewState = EProceduralSignalVisualState::RedLeftArrow;
						}
						else if (TurnType == ETurnType::RightTurn)
						{
							InitialPreviewState = EProceduralSignalVisualState::GreenRightArrow;
						}
						else
						{
							InitialPreviewState = (HeadSymbol == EProceduralSignalHeadSymbol::StraightArrow)
								? EProceduralSignalVisualState::GreenStraightArrow
								: EProceduralSignalVisualState::GreenFull;
						}

						float RedMask = 0.0f;
						float YellowMask = 0.0f;
						float GreenMask = 0.0f;
						EncodeSignalHeadLensMask(InitialPreviewState, RedMask, YellowMask, GreenMask);
						const float AtlasCell = static_cast<float>(MapSignalStateToAtlasIndex(InitialPreviewState));
						PolyHeadISM->SetCustomData(
							HeadIdx,
							{ RedMask, YellowMask, GreenMask, static_cast<float>(HeadSymbol) },
							false);

						int32 LensIdx = INDEX_NONE;
						if (InOutSet.SignalLensIndicatorISM)
						{
							const FVector LensPos = HeadPos - TravelFwd * 20.0f + FVector(0.0f, 0.0f, DebugLensZOffset);
							LensIdx = InOutSet.SignalLensIndicatorISM->AddInstance(FTransform(LensRot, LensPos, LensScale), true);
							InOutSet.SignalLensIndicatorISM->SetCustomData(
								LensIdx,
								{ AtlasCell, 1.0f, 1.0f, 1.0f },
								false);
						}

						FProceduralSignalHeadBinding& Bind = OutSignalBindings.AddDefaulted_GetRef();
						Bind.IntersectionZoneIndex = Poly.ZoneIndex;
						Bind.EntryId = Edge.EntryId;
						Bind.SignalTurnType = TurnType;
						Bind.HeadSymbol = HeadSymbol;
						Bind.bUseVerticalHead = bUsingVerticalISM;
						Bind.HeadInstanceIndex = HeadIdx;
						Bind.LensIndicatorInstanceIndex = LensIdx;
						Bind.CurrentVisualState = InitialPreviewState;
						Bind.WorldTransform = FTransform(HeadRot, HeadPos, FVector::OneVector);
					};

					for (int32 SpecIdx = 0; SpecIdx < HeadSpecs.Num() && SpecIdx < HeadOffsetsCm.Num(); ++SpecIdx)
					{
						const FVector HeadPos = PolePos - TravelRight * HeadOffsetsCm[SpecIdx] + FVector(0.0f, 0.0f, 595.0f);
						EmitSignalHeadAndLens(HeadPos, HeadSpecs[SpecIdx].Key, HeadSpecs[SpecIdx].Value);
					}

					// 每进口边挂载 1 块主倒计时器（悬臂近杆侧），并同步产出俯视角 HUD 锚点
					int32 CountdownIdx = INDEX_NONE;
					if (Layout.bEnableSignalCountdown && IsValid(InOutSet.SignalCountdownISM.Get()))
					{
						const FVector CountdownPos = PolePos - TravelRight * CountdownOffsetCm + FVector(0.0f, 0.0f, 595.0f);
						CountdownIdx = InOutSet.SignalCountdownISM->AddInstance(FTransform(HeadRot, CountdownPos, FVector::OneVector), true);
						InOutSet.SignalCountdownISM->SetCustomData(CountdownIdx, { -1.0f, -1.0f, 2.0f, 0.0f }, false);
					}
					if (OutCountdownBindings)
					{
						FProceduralSignalCountdownBinding& CDBind = OutCountdownBindings->AddDefaulted_GetRef();
						CDBind.IntersectionZoneIndex = Poly.ZoneIndex;
						CDBind.EntryId = Edge.EntryId;
						CDBind.CombinedAllowedTurns = CombinedAllowedTurns;
						CDBind.CountdownInstanceIndex = CountdownIdx;
						CDBind.HUDAnchorWorldPos = Edge.CenterPos + TravelRight * (HalfW + 85.0f) - TravelFwd * 210.0f + FVector(0.0f, 0.0f, 140.0f);
					}
				}

				if (InOutSet.SignalAuxPoleISM)
				{
					const FQuat AuxRot = FRotationMatrix::MakeFromXZ(TravelFwd, Up).ToQuat();
					InOutSet.SignalAuxPoleISM->AddInstance(FTransform(AuxRot, AuxPos, FVector::OneVector), true);
					++OutStats.SignalPoleCount;

					if (InOutSet.SignalPedHeadISM)
					{
						const FQuat PedRot = FRotationMatrix::MakeFromXZ(-TravelRight, Up).ToQuat();
						const int32 PedIdx = InOutSet.SignalPedHeadISM->AddInstance(FTransform(PedRot, AuxPos + FVector(0.0f, 0.0f, 305.0f), FVector::OneVector), true);
						InOutSet.SignalPedHeadISM->SetCustomData(PedIdx, { 1.0f, 0.0f, 0.0f, 0.0f }, false);
						++OutStats.SignalHeadCount;
					}
				}
			}

			// B) 单行与禁转路侧牌联动
			if (Layout.bEnableRoadsideSigns && InOutSet.RoadsideSignPoleISM)
			{
				int32 SignAtlasIdx = INDEX_NONE;
				bool bUseRectPlate = false;

				if (ForwardCount == 0 && BackwardCount > 0)
				{
					// 0进N出 纯出口单行道：禁止驶入
					SignAtlasIdx = 2;
					bUseRectPlate = false;
				}
				else if (ForwardCount > 0 && BackwardCount == 0)
				{
					// N进0出 纯入口单行道：直行单行道
					SignAtlasIdx = 8;
					bUseRectPlate = true;
				}
				else if (ForwardCount > 0)
				{
					const bool bAllowRight = (CombinedAllowedTurns & static_cast<int32>(EZoneLaneTurnFlags::RightTurn)) != 0;
					const bool bAllowLeft = (CombinedAllowedTurns & static_cast<int32>(EZoneLaneTurnFlags::LeftTurn)) != 0;
					if (!bAllowRight && bAllowLeft)
					{
						SignAtlasIdx = 3; // 禁止右转
						bUseRectPlate = false;
					}
					else if (!bAllowLeft && bAllowRight)
					{
						SignAtlasIdx = 4; // 禁止左转
						bUseRectPlate = false;
					}
				}

				if (SignAtlasIdx != INDEX_NONE)
				{
					const FVector SignPolePos = Edge.CenterPos + TravelRight * (HalfW + 52.0f) - TravelFwd * 460.0f;
					const FQuat SignRot = FRotationMatrix::MakeFromXZ(-TravelFwd, Up).ToQuat();
					InOutSet.RoadsideSignPoleISM->AddInstance(FTransform(SignRot, SignPolePos, FVector::OneVector), true);

					UInstancedStaticMeshComponent* PlateISM = bUseRectPlate
						? InOutSet.RoadsideSignRectISM.Get()
						: InOutSet.RoadsideSignCircleISM.Get();
					if (PlateISM)
					{
						const int32 PlateIdx = PlateISM->AddInstance(
							FTransform(SignRot, SignPolePos + FVector(0.0f, 0.0f, 240.0f), FVector::OneVector), true);
						PlateISM->SetCustomData(PlateIdx, { static_cast<float>(SignAtlasIdx), 1.0f, 1.0f, 1.0f }, false);
						++OutStats.RoadsideSignCount;
					}
				}
			}
		}
	}

	UpdateDebugSignalIndicatorVisibility(InOutSet, false);
}

bool FCNRoadFacilityAssembler::ResolveIntersectionUsesVerticalHeads(
	const URoadProceduralStyleDataAsset* Style,
	const int32 LayoutSeed,
	const int32 ZoneIndex)
{
	if (!Style)
	{
		return false;
	}
	switch (Style->LayoutParams.SignalHeadOrientationMode)
	{
	case EProceduralSignalOrientationMode::ForceHorizontal:
		return false;
	case EProceduralSignalOrientationMode::ForceVertical:
		return true;
	case EProceduralSignalOrientationMode::AutoRandom:
	default:
	{
		const uint32 H = HashCombineFast(GetTypeHash(LayoutSeed), GetTypeHash(ZoneIndex));
		return ((H & 1u) != 0);
	}
	}
}

void FCNRoadFacilityAssembler::BuildSignalHeadSpecsForAllowedTurns(
	const int32 CombinedAllowedTurns,
	TArray<TPair<ETurnType, EProceduralSignalHeadSymbol>>& OutSpecs)
{
	OutSpecs.Reset();
	const bool bHasLeft = (CombinedAllowedTurns & static_cast<int32>(EZoneLaneTurnFlags::LeftTurn)) != 0;
	const bool bHasStraight = (CombinedAllowedTurns & static_cast<int32>(EZoneLaneTurnFlags::Straight)) != 0;
	const bool bHasRight = (CombinedAllowedTurns & static_cast<int32>(EZoneLaneTurnFlags::RightTurn)) != 0;

	if (bHasLeft)
	{
		OutSpecs.Emplace(ETurnType::LeftTurn, EProceduralSignalHeadSymbol::LeftArrow);
	}
	if (bHasStraight)
	{
		const EProceduralSignalHeadSymbol StraightSym = (bHasLeft && bHasRight)
			? EProceduralSignalHeadSymbol::StraightArrow
			: EProceduralSignalHeadSymbol::FullCircle;
		OutSpecs.Emplace(ETurnType::Straight, StraightSym);
	}
	if (bHasRight)
	{
		OutSpecs.Emplace(ETurnType::RightTurn, EProceduralSignalHeadSymbol::RightArrow);
	}
	if (OutSpecs.IsEmpty())
	{
		OutSpecs.Emplace(ETurnType::Straight, EProceduralSignalHeadSymbol::FullCircle);
	}
}

void FCNRoadFacilityAssembler::EncodeSignalHeadLensMask(
	const EProceduralSignalVisualState State,
	float& OutRed,
	float& OutYellow,
	float& OutGreen)
{
	OutRed = 0.0f;
	OutYellow = 0.0f;
	OutGreen = 0.0f;

	switch (State)
	{
	case EProceduralSignalVisualState::RedFull:
	case EProceduralSignalVisualState::RedStraightArrow:
	case EProceduralSignalVisualState::RedLeftArrow:
	case EProceduralSignalVisualState::PedRed:
		OutRed = 1.0f;
		break;

	case EProceduralSignalVisualState::YellowFull:
		OutYellow = 1.0f;
		break;

	case EProceduralSignalVisualState::GreenFull:
	case EProceduralSignalVisualState::GreenStraightArrow:
	case EProceduralSignalVisualState::GreenLeftArrow:
	case EProceduralSignalVisualState::GreenRightArrow:
	case EProceduralSignalVisualState::GreenUTurn:
	case EProceduralSignalVisualState::PedGreen:
		OutGreen = 1.0f;
		break;

	case EProceduralSignalVisualState::Off:
	default:
		break;
	}
}

void FCNRoadFacilityAssembler::UpdateDebugSignalIndicatorVisibility(
	FCNRoadFacilityISMSet& InOutSet,
	const bool bForceShow)
{
	UInstancedStaticMeshComponent* LensISM = InOutSet.SignalLensIndicatorISM.Get();
	if (!IsValid(LensISM))
	{
		return;
	}

	const bool bShow = bForceShow || (CVarDebugSignalIndicator.GetValueOnGameThread() != 0);
	LensISM->SetVisibility(bShow, false);
	LensISM->SetHiddenInGame(!bShow, false);
}

void FCNRoadFacilityAssembler::ApplySignalHeadVisualState(
	FCNRoadFacilityISMSet& InOutSet,
	FProceduralSignalHeadBinding& InOutBinding,
	const EProceduralSignalVisualState NewState,
	const bool bMarkRenderStateDirty)
{
	InOutBinding.CurrentVisualState = NewState;
	const float AtlasCell = static_cast<float>(MapSignalStateToAtlasIndex(NewState));

	UInstancedStaticMeshComponent* HeadISM = InOutBinding.bUseVerticalHead
		? InOutSet.SignalVehHeadVertISM.Get()
		: InOutSet.SignalVehHeadISM.Get();
	if (IsValid(HeadISM) && InOutBinding.HeadInstanceIndex != INDEX_NONE
		&& InOutBinding.HeadInstanceIndex < HeadISM->GetInstanceCount())
	{
		float RedMask = 0.0f;
		float YellowMask = 0.0f;
		float GreenMask = 0.0f;
		EncodeSignalHeadLensMask(NewState, RedMask, YellowMask, GreenMask);
		HeadISM->SetCustomData(
			InOutBinding.HeadInstanceIndex,
			{ RedMask, YellowMask, GreenMask, static_cast<float>(InOutBinding.HeadSymbol) },
			bMarkRenderStateDirty);
	}

	UInstancedStaticMeshComponent* LensISM = InOutSet.SignalLensIndicatorISM.Get();
	if (IsValid(LensISM) && InOutBinding.LensIndicatorInstanceIndex != INDEX_NONE
		&& InOutBinding.LensIndicatorInstanceIndex < LensISM->GetInstanceCount())
	{
		LensISM->SetCustomData(InOutBinding.LensIndicatorInstanceIndex, { AtlasCell, 1.0f, 1.0f, 1.0f }, bMarkRenderStateDirty);
	}
}

int32 FCNRoadFacilityAssembler::SyncTrafficLightVisualStates(
	const UTrafficLightSubsystem* LightSubsystem,
	FCNRoadFacilityISMSet& InOutSet,
	TArray<FProceduralSignalHeadBinding>& InOutBindings)
{
	int32 UpdatedCount = 0;
	UInstancedStaticMeshComponent* HeadISM = InOutSet.SignalVehHeadISM.Get();
	UInstancedStaticMeshComponent* VertHeadISM = InOutSet.SignalVehHeadVertISM.Get();
	UInstancedStaticMeshComponent* LensISM = InOutSet.SignalLensIndicatorISM.Get();

	for (int32 i = 0; i < InOutBindings.Num(); ++i)
	{
		FProceduralSignalHeadBinding& Binding = InOutBindings[i];
		EProceduralSignalVisualState NextState = EProceduralSignalVisualState::Off;

		if (LightSubsystem)
		{
			FSignalPreviewLampOverride PreviewOverride;
			if (LightSubsystem->GetIntersectionSignalPreviewOverride(Binding.IntersectionZoneIndex, PreviewOverride))
			{
				if (PreviewOverride.bInClearance)
				{
					NextState = EProceduralSignalVisualState::YellowFull;
				}
				else
				{
					const int32 SideMask = PreviewOverride.OpenTurnMaskBySide.FindRef(Binding.EntryId);
					const int32 BindingTurnFlag = TrafficSignalUtils::TurnTypeToTurnFlags(Binding.SignalTurnType);
					const bool bTurnOpen = (SideMask & BindingTurnFlag) != 0;
					switch (Binding.SignalTurnType)
					{
					case ETurnType::LeftTurn:
						NextState = bTurnOpen ? EProceduralSignalVisualState::GreenLeftArrow : EProceduralSignalVisualState::RedLeftArrow;
						break;
					case ETurnType::RightTurn:
						NextState = bTurnOpen ? EProceduralSignalVisualState::GreenRightArrow : EProceduralSignalVisualState::RedFull;
						break;
					case ETurnType::Straight:
					default:
						NextState = bTurnOpen ? EProceduralSignalVisualState::GreenStraightArrow : EProceduralSignalVisualState::RedStraightArrow;
						break;
					}
				}
			}
			else if (const FIntersectionData* IntersectionData = LightSubsystem->IntersectionDatas.Find(Binding.IntersectionZoneIndex))
			{
				const FSide* MatchedSide = nullptr;
				for (const FSide& CandidateSide : IntersectionData->Sides)
				{
					if (CandidateSide.EntryIndex.Contains(static_cast<uint8>(Binding.EntryId)))
					{
						MatchedSide = &CandidateSide;
						break;
					}
				}
				if (!MatchedSide && IntersectionData->Sides.IsValidIndex(Binding.EntryId))
				{
					MatchedSide = &IntersectionData->Sides[Binding.EntryId];
				}
				if (MatchedSide)
				{
					const FSide& Side = *MatchedSide;
					auto EvaluateLanesSignal = [LightSubsystem, IntersectionData](const TArray<int32>& Lanes, bool& bOutGreen, bool& bOutYellow, bool& bOutHasSnapshot)
					{
						bOutGreen = false;
						bOutYellow = false;
						bOutHasSnapshot = false;
						for (const int32 LaneIdx : Lanes)
						{
							const ELaneSignalState FastState = LightSubsystem->QueryLaneSignalStateFast(LaneIdx);
							if (FastState != ELaneSignalState::Uncontrolled)
							{
								bOutHasSnapshot = true;
								if (FastState == ELaneSignalState::Green)
								{
									bOutGreen = true;
									return;
								}
								if (FastState == ELaneSignalState::Yellow)
								{
									bOutYellow = true;
								}
							}
							else if (IntersectionData->OpenLanes.FindRef(LaneIdx))
							{
								bOutGreen = true;
							}
						}
					};

					TArray<int32> TurnLanes;
					Side.TurnTypeToLanes.MultiFind(Binding.SignalTurnType, TurnLanes);

					if (TurnLanes.Num() > 0)
					{
						bool bAnyGreen = false;
						bool bAnyYellow = false;
						bool bHasSnapshot = false;
						EvaluateLanesSignal(TurnLanes, bAnyGreen, bAnyYellow, bHasSnapshot);

						if (!bAnyGreen && bHasSnapshot && bAnyYellow)
						{
							NextState = EProceduralSignalVisualState::YellowFull;
						}
						else
						{
							switch (Binding.SignalTurnType)
							{
							case ETurnType::LeftTurn:
								NextState = bAnyGreen ? EProceduralSignalVisualState::GreenLeftArrow : EProceduralSignalVisualState::RedLeftArrow;
								break;
							case ETurnType::RightTurn:
								NextState = bAnyGreen ? EProceduralSignalVisualState::GreenRightArrow : EProceduralSignalVisualState::RedFull;
								break;
							case ETurnType::Straight:
							default:
								NextState = bAnyGreen ? EProceduralSignalVisualState::GreenStraightArrow : EProceduralSignalVisualState::RedStraightArrow;
								break;
							}
						}
					}
					else if (Side.Lanes.Num() > 0)
					{
						bool bAnyGreen = false;
						bool bAnyYellow = false;
						bool bHasSnapshot = false;
						EvaluateLanesSignal(Side.Lanes, bAnyGreen, bAnyYellow, bHasSnapshot);
						if (!bAnyGreen && bHasSnapshot && bAnyYellow)
						{
							NextState = EProceduralSignalVisualState::YellowFull;
						}
						else
						{
							NextState = bAnyGreen ? EProceduralSignalVisualState::GreenFull : EProceduralSignalVisualState::RedFull;
						}
					}
				}
			}
		}

		const bool bIsLast = (i + 1 == InOutBindings.Num());
		if (Binding.CurrentVisualState != NextState || bIsLast)
		{
			ApplySignalHeadVisualState(InOutSet, Binding, NextState, bIsLast);
			++UpdatedCount;
		}
	}

	if (UpdatedCount > 0)
	{
		if (IsValid(HeadISM))
		{
			HeadISM->MarkRenderStateDirty();
		}
		if (IsValid(VertHeadISM))
		{
			VertHeadISM->MarkRenderStateDirty();
		}
		if (IsValid(LensISM))
		{
			LensISM->MarkRenderStateDirty();
		}
	}
	return UpdatedCount;
}

int32 FCNRoadFacilityAssembler::SyncTrafficLightCountdowns(
	const UTrafficLightSubsystem* LightSubsystem,
	const URoadProceduralStyleDataAsset* Style,
	FCNRoadFacilityISMSet& InOutSet,
	TArray<FProceduralSignalCountdownBinding>& InOutCountdowns)
{
	UInstancedStaticMeshComponent* CountdownISM = InOutSet.SignalCountdownISM.Get();
	const int32 ThresholdSec = Style ? FMath::Max(0, Style->LayoutParams.CountdownDisplayThresholdSeconds) : 0;
	int32 UpdatedCount = 0;

	for (FProceduralSignalCountdownBinding& Bind : InOutCountdowns)
	{
		FEdgeSignalCountdownSnapshot Snapshot;
		const bool bHasSnapshot = LightSubsystem
			&& LightSubsystem->QueryEdgeSignalCountdownState(Bind.IntersectionZoneIndex, Bind.EntryId, Bind.CombinedAllowedTurns, Snapshot)
			&& Snapshot.bValid;

		const ELaneSignalState NextState = bHasSnapshot ? Snapshot.PrimaryState : ELaneSignalState::Uncontrolled;
		const int32 NextSeconds = bHasSnapshot ? Snapshot.PrimaryRemainingSeconds : -1;

		if (Bind.LastDisplayedSeconds == NextSeconds && Bind.LastDisplayedState == NextState)
		{
			continue;
		}
		Bind.LastDisplayedSeconds = NextSeconds;
		Bind.LastDisplayedState = NextState;

		if (IsValid(CountdownISM)
			&& Bind.CountdownInstanceIndex != INDEX_NONE
			&& Bind.CountdownInstanceIndex < CountdownISM->GetInstanceCount())
		{
			const bool bShow = bHasSnapshot && NextSeconds >= 0 && (ThresholdSec <= 0 || NextSeconds <= ThresholdSec);
			float Tens = -1.0f;
			float Ones = -1.0f;
			if (bShow)
			{
				const int32 ClampedSec = FMath::Clamp(NextSeconds, 0, 99);
				Tens = (ClampedSec >= 10) ? static_cast<float>(ClampedSec / 10) : -1.0f;
				Ones = static_cast<float>(ClampedSec % 10);
			}
			const float ColorMode = (NextState == ELaneSignalState::Red)
				? 0.0f
				: ((NextState == ELaneSignalState::Yellow) ? 1.0f : 2.0f);
			CountdownISM->SetCustomData(
				Bind.CountdownInstanceIndex,
				{ Tens, Ones, ColorMode, bShow ? 1.0f : 0.0f },
				false);
			++UpdatedCount;
		}
	}

	if (UpdatedCount > 0 && IsValid(CountdownISM))
	{
		CountdownISM->MarkRenderStateDirty();
	}
	return UpdatedCount;
}
