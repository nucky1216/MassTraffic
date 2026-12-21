#include "RoadProceduralGen/RoadBaseMeshBuilder.h"

#include "Components/SplineMeshComponent.h"
#include "Components/StaticMeshComponent.h"
#include "Engine/CollisionProfile.h"
#include "Engine/StaticMesh.h"
#include "GameFramework/Actor.h"
#include "Materials/MaterialInterface.h"
#include "ProceduralMeshComponent.h"
#include "RoadProceduralGen/RoadGraphTopologyExtractor.h"
#include "RoadProceduralGen/RoadMarkingCPDDriver.h"

namespace
{
	USplineMeshComponent* SpawnConfiguredSplineMesh(
		AActor* Owner,
		USceneComponent* RootComp,
		UStaticMesh* Mesh,
		UMaterialInterface* OverrideMat,
		const FVector& StartWorldPos,
		const FVector& StartWorldTangent,
		const FVector& EndWorldPos,
		const FVector& EndWorldTangent,
		const FVector2D& ScaleAcrossYAndZ,
		const bool bEnableCollision,
		const bool bCastShadow)
	{
		if (!Owner || !RootComp || !Mesh)
		{
			return nullptr;
		}

		const FTransform ActorInv = Owner->GetActorTransform().Inverse();
		const FVector LocalStartPos = ActorInv.TransformPosition(StartWorldPos);
		const FVector LocalEndPos = ActorInv.TransformPosition(EndWorldPos);
		const FVector LocalStartTan = ActorInv.TransformVectorNoScale(StartWorldTangent);
		const FVector LocalEndTan = ActorInv.TransformVectorNoScale(EndWorldTangent);

		USplineMeshComponent* Comp = NewObject<USplineMeshComponent>(Owner, NAME_None, RF_Transient);
		Comp->SetMobility(EComponentMobility::Movable);
		Comp->SetupAttachment(RootComp);
		Comp->SetStaticMesh(Mesh);
		Comp->SetForwardAxis(ESplineMeshAxis::X, false);
		Comp->SetSplineUpDir(FVector::UpVector, false);
		// 注意：ForwardAxis::X 时 SliceTransform.SetScale3D(1, Scale.X, Scale.Y) -> Scale.X=横宽Y, Scale.Y=高Z
		Comp->SetStartScale(ScaleAcrossYAndZ, false);
		Comp->SetEndScale(ScaleAcrossYAndZ, false);
		Comp->SetStartAndEnd(LocalStartPos, LocalStartTan, LocalEndPos, LocalEndTan, true);

		if (OverrideMat)
		{
			Comp->SetMaterial(0, OverrideMat);
		}

		Comp->SetCastShadow(bCastShadow);
		if (bEnableCollision)
		{
			Comp->SetCollisionEnabled(ECollisionEnabled::QueryOnly);
			Comp->SetCollisionProfileName(UCollisionProfile::BlockAll_ProfileName);
		}
		else
		{
			Comp->SetCollisionEnabled(ECollisionEnabled::NoCollision);
		}

		Owner->AddInstanceComponent(Comp);
		Comp->RegisterComponent();
		return Comp;
	}

	/**
	 * 沿偏移边铺设固定截面单侧构件（如 Curb_1m / Sidewalk_1m / ElevatedGuardrail_1m / ElevatedRampWall_1m）。
	 * SideOutwardSign > 0 表示该构件原始几何位于 +Y 外侧；当偏移方向为 +Right（与 +Y 同向）时正向铺设，
	 * 当偏移方向为 -Right（与 -Y 反向）时按 End->Start 反向铺设，确保外扩朝外、倒角朝内、+Z 永远朝上。
	 * 可选 SkipWindowsM 支持为路口人行道 CurbCut 缓坡让出窗口，避免重叠 Z-Fighting。
	 */
	/** 根据路缘石网格实际包围盒计算匹配 TargetWidthCm 的横向缩放与外推纠偏，保证内缘紧贴沥青、外缘紧贴人行道零缝隙 */
	void ComputeAlignedCurbSplineFit(
		const UStaticMesh* CurbMesh,
		const float TargetWidthCm,
		float& OutCurbSign,
		float& OutScaleY,
		float& OutInnerEdgePivotShiftCm)
	{
		OutCurbSign = FRoadBaseMeshBuilder::DetectSideProfileOutwardSign(CurbMesh);
		OutScaleY = 1.0f;
		OutInnerEdgePivotShiftCm = 0.0f;
		if (!CurbMesh || TargetWidthCm <= 1.0f)
		{
			return;
		}
		const FBox Box = CurbMesh->GetBoundingBox();
		if (!Box.IsValid)
		{
			return;
		}
		const float RawWidthY = static_cast<float>(Box.GetSize().Y);
		if (RawWidthY > 1.0f)
		{
			OutScaleY = FMath::Clamp(TargetWidthCm / RawWidthY, 0.25f, 4.0f);
		}
		OutInnerEdgePivotShiftCm = (OutCurbSign >= 0.0f)
			? static_cast<float>(-Box.Min.Y) * OutScaleY
			: static_cast<float>(Box.Max.Y) * OutScaleY;
	}

	int32 BuildSideStripSplineMeshes(
		AActor* Owner,
		USceneComponent* RootComp,
		UStaticMesh* Mesh,
		const TArray<FRoadSplineSample>& Samples,
		const float SignedRightOffsetCm,
		const float SideOutwardSign,
		const bool bCastShadow,
		TConstArrayView<FVector2D> SkipWindowsM,
		FRoadSegmentBuiltComponents& OutBuiltSegment,
		TArray<TObjectPtr<UActorComponent>>& InOutAllGeneratedComponents,
		const float ScaleAcrossY = 1.0f)
	{
		if (!Mesh || Samples.Num() < 2)
		{
			return 0;
		}

		int32 SpawnedCount = 0;
		const bool bMatchesPositiveYSide = (SignedRightOffsetCm * SideOutwardSign) >= 0.0f;
		for (int32 i = 0; i < Samples.Num() - 1; ++i)
		{
			const FRoadSplineSample& S0 = Samples[i];
			const FRoadSplineSample& S1 = Samples[i + 1];
			const float MidArcM = 0.5f * (S0.AccumDistM + S1.AccumDistM);

			bool bSkipChunk = false;
			for (const FVector2D& Win : SkipWindowsM)
			{
				if (MidArcM >= Win.X && MidArcM <= Win.Y)
				{
					bSkipChunk = true;
					break;
				}
			}
			if (bSkipChunk)
			{
				continue;
			}

			const FVector P0 = S0.WorldPos + S0.Right * SignedRightOffsetCm;
			const FVector P1 = S1.WorldPos + S1.Right * SignedRightOffsetCm;
			const float SegLenCm = FMath::Max(10.0f, FVector::Dist(P0, P1));
			const FVector Tan0 = S0.Forward * SegLenCm;
			const FVector Tan1 = S1.Forward * SegLenCm;

			USplineMeshComponent* Comp = bMatchesPositiveYSide
				? SpawnConfiguredSplineMesh(Owner, RootComp, Mesh, nullptr, P0, Tan0, P1, Tan1, FVector2D(ScaleAcrossY, 1.0f), false, bCastShadow)
				: SpawnConfiguredSplineMesh(Owner, RootComp, Mesh, nullptr, P1, -Tan1, P0, -Tan0, FVector2D(ScaleAcrossY, 1.0f), false, bCastShadow);

			if (Comp)
			{
				OutBuiltSegment.AuxiliaryComponents.Add(Comp);
				InOutAllGeneratedComponents.Add(Comp);
				++SpawnedCount;
			}
		}
		return SpawnedCount;
	}

	UStaticMeshComponent* SpawnBaseStaticProp(
		AActor* Owner,
		USceneComponent* RootComp,
		UStaticMesh* Mesh,
		const FVector& WorldPos,
		const FRotator& WorldRot,
		const FVector& WorldScale,
		const bool bCastShadow,
		FRoadSegmentBuiltComponents& OutBuiltSegment,
		TArray<TObjectPtr<UActorComponent>>& InOutAllGeneratedComponents)
	{
		if (!Owner || !RootComp || !Mesh)
		{
			return nullptr;
		}
		UStaticMeshComponent* Comp = NewObject<UStaticMeshComponent>(Owner, NAME_None, RF_Transient);
		Comp->SetMobility(EComponentMobility::Movable);
		Comp->SetupAttachment(RootComp);
		Comp->SetStaticMesh(Mesh);
		Comp->SetWorldLocationAndRotation(WorldPos, WorldRot);
		Comp->SetWorldScale3D(WorldScale);
		Comp->SetCastShadow(bCastShadow);
		Comp->SetCollisionEnabled(ECollisionEnabled::NoCollision);
		Owner->AddInstanceComponent(Comp);
		Comp->RegisterComponent();
		OutBuiltSegment.AuxiliaryComponents.Add(Comp);
		InOutAllGeneratedComponents.Add(Comp);
		return Comp;
	}
}

float FRoadBaseMeshBuilder::DetectSideProfileOutwardSign(const UStaticMesh* SideProfileMesh)
{
	if (!SideProfileMesh)
	{
		return 1.0f;
	}
	const FBox LocalBox = SideProfileMesh->GetBoundingBox();
	return (LocalBox.GetCenter().Y >= 0.0f) ? 1.0f : -1.0f;
}

void FRoadBaseMeshBuilder::BuildSegmentBase(
	AActor* Owner,
	USceneComponent* RootComp,
	const FRoadSegmentTopology& Segment,
	const URoadProceduralStyleDataAsset* Style,
	const FRoadMarkingCPDValues& BaseCPD,
	FRoadSegmentBuiltComponents& OutBuiltSegment,
	TArray<TObjectPtr<UActorComponent>>& InOutAllGeneratedComponents,
	FRoadBaseMeshStats& InOutBaseStats,
	const bool bForceBridgeTruss)
{
	if (!Owner || !RootComp || !Style || Segment.Samples.Num() < 2)
	{
		return;
	}

	OutBuiltSegment.SnapshotIndex = Segment.SnapshotIndex;

	const float WidthScaleY = FMath::Max(1.0f, Segment.TotalWidthCm) / 100.0f;
	const float HalfWidthCm = Segment.TotalWidthCm * 0.5f;
	const FRoadProceduralLayoutParams& Layout = Style->LayoutParams;

	// 1. 沥青路面主带（按 Sample 分块，每块注入独立物理弧长 CPD[14..15] 确保虚线连续）
	if (UStaticMesh* AsphaltMesh = Style->BaseMesh.AsphaltStrip_1m.Get())
	{
		for (int32 i = 0; i < Segment.Samples.Num() - 1; ++i)
		{
			const FRoadSplineSample& S0 = Segment.Samples[i];
			const FRoadSplineSample& S1 = Segment.Samples[i + 1];
			const float ChordCm = FMath::Max(10.0f, FVector::Dist(S0.WorldPos, S1.WorldPos));
			const float ChunkStartArcM = S0.AccumDistM;
			const float ChunkLenM = FMath::Max(0.01f, S1.AccumDistM - S0.AccumDistM);
			const float TangentLenCm = FMath::Max(ChordCm, ChunkLenM * 100.0f);

			USplineMeshComponent* AsphaltComp = SpawnConfiguredSplineMesh(
				Owner,
				RootComp,
				AsphaltMesh,
				Style->BaseMesh.AsphaltMarkingMaterial.Get(),
				S0.WorldPos,
				S0.Forward * TangentLenCm,
				S1.WorldPos,
				S1.Forward * TangentLenCm,
				FVector2D(WidthScaleY, 1.0f),
				true,
				false);

			if (AsphaltComp)
			{
				FRoadMarkingCPDDriver::ApplyToSplineMeshChunk(AsphaltComp, BaseCPD, ChunkStartArcM, ChunkLenM);
				OutBuiltSegment.AsphaltSplineMeshes.Add(AsphaltComp);
				OutBuiltSegment.ChunkStartArcsM.Add(ChunkStartArcM);
				OutBuiltSegment.ChunkLengthsM.Add(ChunkLenM);
				InOutAllGeneratedComponents.Add(AsphaltComp);
			}
		}
	}

	// 2. 地面路缘石+人行道+无障碍缘石缓坡 OR 高架箱梁+护栏/匝道防眩墙+分流鼻岛+钢桁架桥+桥墩
	if (!Segment.bIsElevated)
	{
		TArray<FVector2D> CurbCutSkipWindowsM;
		UStaticMesh* CurbCutMesh = Style->BaseMesh.SidewalkRamp_CurbCut.Get();
		if (CurbCutMesh && Segment.TotalLengthM > 8.0f)
		{
			const float RampOutwardSign = DetectSideProfileOutwardSign(CurbCutMesh);
			auto TrySpawnCurbCutAtArc = [&](const float RampCenterArcM)
			{
				FVector Pos, Fwd, Right, Up;
				if (!FRoadGraphTopologyExtractor::SampleSplineAtArcLengthM(Segment.Samples, RampCenterArcM, Pos, Fwd, Right, Up))
				{
					return;
				}
				CurbCutSkipWindowsM.Add(FVector2D(RampCenterArcM - 1.25f, RampCenterArcM + 1.25f));

				// 本地 +Y/+Y' 随 RampOutwardSign 动态适配，确保从路缘石面向外伸向人行道
				const FRotator PosSideRot = FRotationMatrix::MakeFromYZ(Right * RampOutwardSign, Up).Rotator();
				if (SpawnBaseStaticProp(Owner, RootComp, CurbCutMesh, Pos + Right * HalfWidthCm, PosSideRot, FVector::OneVector, false, OutBuiltSegment, InOutAllGeneratedComponents))
				{
					++InOutBaseStats.SidewalkRampCount;
				}

				const FRotator NegSideRot = FRotationMatrix::MakeFromYZ(-Right * RampOutwardSign, Up).Rotator();
				if (SpawnBaseStaticProp(Owner, RootComp, CurbCutMesh, Pos - Right * HalfWidthCm, NegSideRot, FVector::OneVector, false, OutBuiltSegment, InOutAllGeneratedComponents))
				{
					++InOutBaseStats.SidewalkRampCount;
				}
			};

			if (Segment.StartPolygonSnapIdx != INDEX_NONE)
			{
				const float StartRampArcM = FMath::Clamp(Layout.CrosswalkWidthCm * 0.005f + 0.25f, 1.0f, Segment.TotalLengthM * 0.35f);
				TrySpawnCurbCutAtArc(StartRampArcM);
			}
			if (Segment.EndPolygonSnapIdx != INDEX_NONE)
			{
				const float EndRampArcM = FMath::Clamp(Segment.TotalLengthM - (Layout.CrosswalkWidthCm * 0.005f + 0.25f), Segment.TotalLengthM * 0.65f, Segment.TotalLengthM - 1.0f);
				TrySpawnCurbCutAtArc(EndRampArcM);
			}
		}

		if (UStaticMesh* CurbMesh = Style->BaseMesh.Curb_1m.Get())
		{
			float CurbSign = 1.0f, CurbScaleY = 1.0f, CurbShiftCm = 0.0f;
			ComputeAlignedCurbSplineFit(CurbMesh, Layout.CurbWidthCm, CurbSign, CurbScaleY, CurbShiftCm);
			const float AlignedOffsetCm = HalfWidthCm + CurbShiftCm;
			BuildSideStripSplineMeshes(Owner, RootComp, CurbMesh, Segment.Samples, +AlignedOffsetCm, CurbSign, true, CurbCutSkipWindowsM, OutBuiltSegment, InOutAllGeneratedComponents, CurbScaleY);
			BuildSideStripSplineMeshes(Owner, RootComp, CurbMesh, Segment.Samples, -AlignedOffsetCm, CurbSign, true, CurbCutSkipWindowsM, OutBuiltSegment, InOutAllGeneratedComponents, CurbScaleY);
		}

		if (UStaticMesh* SidewalkMesh = Style->BaseMesh.Sidewalk_1m.Get())
		{
			const float SidewalkSign = DetectSideProfileOutwardSign(SidewalkMesh);
			const float OffsetCm = HalfWidthCm + Layout.CurbWidthCm;
			BuildSideStripSplineMeshes(Owner, RootComp, SidewalkMesh, Segment.Samples, +OffsetCm, SidewalkSign, true, CurbCutSkipWindowsM, OutBuiltSegment, InOutAllGeneratedComponents);
			BuildSideStripSplineMeshes(Owner, RootComp, SidewalkMesh, Segment.Samples, -OffsetCm, SidewalkSign, true, CurbCutSkipWindowsM, OutBuiltSegment, InOutAllGeneratedComponents);
		}
	}
	else
	{
		const bool bIsOneWayRamp = (Segment.DividerVMin < 0.0f);

		if (UStaticMesh* DeckMesh = Style->BaseMesh.ElevatedDeck_1m.Get())
		{
			const float DeckWidthScaleY = (Segment.TotalWidthCm + 90.0f) / 100.0f;
			for (int32 i = 0; i < Segment.Samples.Num() - 1; ++i)
			{
				const FRoadSplineSample& S0 = Segment.Samples[i];
				const FRoadSplineSample& S1 = Segment.Samples[i + 1];
				const float ChordCm = FMath::Max(10.0f, FVector::Dist(S0.WorldPos, S1.WorldPos));
				const float ChunkLenCm = FMath::Max(ChordCm, (S1.AccumDistM - S0.AccumDistM) * 100.0f);

				if (USplineMeshComponent* DeckComp = SpawnConfiguredSplineMesh(
					Owner,
					RootComp,
					DeckMesh,
					nullptr,
					S0.WorldPos,
					S0.Forward * ChunkLenCm,
					S1.WorldPos,
					S1.Forward * ChunkLenCm,
					FVector2D(DeckWidthScaleY, 1.0f),
					true,
					true))
				{
					OutBuiltSegment.AuxiliaryComponents.Add(DeckComp);
					InOutAllGeneratedComponents.Add(DeckComp);
				}
			}
		}

		// 单向高架匝道采用防眩护墙 SM_Road_ElevatedRampWall_1m，双向高架主线采用标准混凝土护栏
		UStaticMesh* RampWallMesh = bIsOneWayRamp ? Style->BaseMesh.ElevatedRampWall_1m.Get() : nullptr;
		if (RampWallMesh)
		{
			const float WallSign = DetectSideProfileOutwardSign(RampWallMesh);
			InOutBaseStats.ElevatedRampWallCount += BuildSideStripSplineMeshes(
				Owner, RootComp, RampWallMesh, Segment.Samples, +HalfWidthCm, WallSign, true, {}, OutBuiltSegment, InOutAllGeneratedComponents);
			InOutBaseStats.ElevatedRampWallCount += BuildSideStripSplineMeshes(
				Owner, RootComp, RampWallMesh, Segment.Samples, -HalfWidthCm, WallSign, true, {}, OutBuiltSegment, InOutAllGeneratedComponents);
		}
		else if (UStaticMesh* GuardrailMesh = Style->BaseMesh.ElevatedGuardrail_1m.Get())
		{
			const float RailSign = DetectSideProfileOutwardSign(GuardrailMesh);
			BuildSideStripSplineMeshes(Owner, RootComp, GuardrailMesh, Segment.Samples, +HalfWidthCm, RailSign, true, {}, OutBuiltSegment, InOutAllGeneratedComponents);
			BuildSideStripSplineMeshes(Owner, RootComp, GuardrailMesh, Segment.Samples, -HalfWidthCm, RailSign, true, {}, OutBuiltSegment, InOutAllGeneratedComponents);
		}

		// 高架汇合/分流处导流防撞岛 SM_Road_GoreIsland
		if (UStaticMesh* GoreMesh = Style->BaseMesh.GoreIsland.Get())
		{
			if (Segment.TotalLengthM >= 10.0f)
			{
				auto SpawnGoreAt = [&](const float ArcM, const bool bPointBackward, const float LateralOffsetCm)
				{
					FVector Pos, Fwd, Right, Up;
					if (FRoadGraphTopologyExtractor::SampleSplineAtArcLengthM(Segment.Samples, ArcM, Pos, Fwd, Right, Up))
					{
						const FVector NoseFwd = bPointBackward ? -Fwd : Fwd;
						const FRotator GoreRot = FRotationMatrix::MakeFromXZ(NoseFwd, Up).Rotator();
						const FVector WorldPos = Pos + Right * LateralOffsetCm;
						if (SpawnBaseStaticProp(Owner, RootComp, GoreMesh, WorldPos, GoreRot, FVector(1.0f, 0.75f, 1.0f), true, OutBuiltSegment, InOutAllGeneratedComponents))
						{
							++InOutBaseStats.GoreIslandCount;
						}
					}
				};

				if (bIsOneWayRamp)
				{
					if (Segment.StartPolygonSnapIdx != INDEX_NONE)
					{
						SpawnGoreAt(FMath::Min(4.5f, Segment.TotalLengthM * 0.35f), true, HalfWidthCm + 120.0f);
					}
					if (Segment.EndPolygonSnapIdx != INDEX_NONE)
					{
						SpawnGoreAt(FMath::Max(Segment.TotalLengthM - 4.5f, Segment.TotalLengthM * 0.65f), false, HalfWidthCm + 120.0f);
					}
				}
				else if (Segment.DividerVMin >= 0.0f)
				{
					const float DividerRightOffsetCm = (0.5f - 0.5f * (Segment.DividerVMin + Segment.DividerVMax)) * Segment.TotalWidthCm;
					if (Segment.StartPolygonSnapIdx != INDEX_NONE)
					{
						SpawnGoreAt(FMath::Min(4.5f, Segment.TotalLengthM * 0.35f), true, DividerRightOffsetCm);
					}
					if (Segment.EndPolygonSnapIdx != INDEX_NONE)
					{
						SpawnGoreAt(FMath::Max(Segment.TotalLengthM - 4.5f, Segment.TotalLengthM * 0.65f), false, DividerRightOffsetCm);
					}
				}
			}
		}

		// 10m 华伦式钢桁架桥 (net clear width = 13.4m = 1340cm -> Scale.Y = TotalWidthCm / 1340.0f)
		if ((Segment.bHasBridgeTruss || bForceBridgeTruss) && Segment.TotalLengthM >= 6.0f)
		{
			if (UStaticMesh* TrussMesh = Style->BaseMesh.SteelBridgeTruss_10m.Get())
			{
				const float TrussScaleY = FMath::Max(0.5f, Segment.TotalWidthCm / 1340.0f);
				const float MarginM = (Segment.StartPolygonSnapIdx != INDEX_NONE || Segment.EndPolygonSnapIdx != INDEX_NONE) ? 1.5f : 0.0f;
				const float UsableLenM = Segment.TotalLengthM - 2.0f * MarginM;

				if (UsableLenM >= 10.0f)
				{
					const int32 BayCount = FMath::Max(1, FMath::FloorToInt(UsableLenM / 10.0f));
					const float FirstCenterM = 0.5f * (Segment.TotalLengthM - static_cast<float>(BayCount) * 10.0f) + 5.0f;
					for (int32 b = 0; b < BayCount; ++b)
					{
						const float ArcM = FirstCenterM + static_cast<float>(b) * 10.0f;
						FVector Pos, Fwd, Right, Up;
						if (FRoadGraphTopologyExtractor::SampleSplineAtArcLengthM(Segment.Samples, ArcM, Pos, Fwd, Right, Up))
						{
							const FRotator TrussRot = FRotationMatrix::MakeFromXZ(Fwd, Up).Rotator();
							if (SpawnBaseStaticProp(Owner, RootComp, TrussMesh, Pos, TrussRot, FVector(1.0f, TrussScaleY, 1.0f), true, OutBuiltSegment, InOutAllGeneratedComponents))
							{
								++InOutBaseStats.BridgeTrussCount;
							}
						}
					}
				}
				else
				{
					const float MidArcM = Segment.TotalLengthM * 0.5f;
					FVector Pos, Fwd, Right, Up;
					if (FRoadGraphTopologyExtractor::SampleSplineAtArcLengthM(Segment.Samples, MidArcM, Pos, Fwd, Right, Up))
					{
						const float TrussScaleX = FMath::Clamp(Segment.TotalLengthM / 10.0f, 0.5f, 1.2f);
						const FRotator TrussRot = FRotationMatrix::MakeFromXZ(Fwd, Up).Rotator();
						if (SpawnBaseStaticProp(Owner, RootComp, TrussMesh, Pos, TrussRot, FVector(TrussScaleX, TrussScaleY, 1.0f), true, OutBuiltSegment, InOutAllGeneratedComponents))
						{
							++InOutBaseStats.BridgeTrussCount;
						}
					}
				}
			}
		}

		if (UStaticMesh* PierMesh = Style->BaseMesh.BridgePier.Get())
		{
			const float PierStepM = FMath::Max(6.0f, Layout.ElevatedPierSpacingCm * 0.01f);
			float NextPierM = PierStepM * 0.5f;
			for (const FRoadSplineSample& Sample : Segment.Samples)
			{
				if (Sample.AccumDistM < NextPierM || Sample.AccumDistM > Segment.TotalLengthM - PierStepM * 0.35f)
				{
					continue;
				}
				// 支座顶在 ElevatedDeck 下表面 Z - 130cm，柱身原始高度 800cm
				const float SoffitZ = Sample.WorldPos.Z - 130.0f;
				if (SoffitZ >= Layout.MinBridgePierHeightCm)
				{
					UStaticMeshComponent* PierComp = NewObject<UStaticMeshComponent>(Owner, NAME_None, RF_Transient);
					PierComp->SetMobility(EComponentMobility::Movable);
					PierComp->SetupAttachment(RootComp);
					PierComp->SetStaticMesh(PierMesh);
					const FRotator YawRot = FRotationMatrix::MakeFromXZ(Sample.Forward.GetSafeNormal2D(), FVector::UpVector).Rotator();
					const float ScaleZ = FMath::Max(0.2f, SoffitZ / 800.0f);
					PierComp->SetWorldLocationAndRotation(FVector(Sample.WorldPos.X, Sample.WorldPos.Y, SoffitZ), YawRot);
					PierComp->SetWorldScale3D(FVector(1.0f, 1.0f, ScaleZ));
					PierComp->SetCastShadow(true);
					Owner->AddInstanceComponent(PierComp);
					PierComp->RegisterComponent();

					OutBuiltSegment.AuxiliaryComponents.Add(PierComp);
					InOutAllGeneratedComponents.Add(PierComp);
				}
				NextPierM = Sample.AccumDistM + PierStepM;
			}
		}
	}
}

UProceduralMeshComponent* FRoadBaseMeshBuilder::BuildIntersectionDeck(
	AActor* Owner,
	USceneComponent* RootComp,
	const FIntersectionPolygonTopology& Intersection,
	const URoadProceduralStyleDataAsset* Style,
	TArray<TObjectPtr<UActorComponent>>& InOutAllGeneratedComponents)
{
	if (!Owner || !RootComp || !Style || Intersection.BoundaryPolygonWorld.Num() < 3)
	{
		return nullptr;
	}

	TArray<FVector2D> PolyXY;
	PolyXY.Reserve(Intersection.BoundaryPolygonWorld.Num());
	for (const FVector& Pt : Intersection.BoundaryPolygonWorld)
	{
		PolyXY.Add(FVector2D(Pt.X, Pt.Y));
	}

	TArray<int32> Triangles;
	if (!FRoadGraphTopologyExtractor::TriangulatePolygon2D_EarClipping(PolyXY, Triangles))
	{
		UE_LOG(LogRoadProceduralGen, Warning, TEXT("路口 Polygon (Snapshot %d) 2D Ear-Clipping 剖分失败。"), Intersection.SnapshotIndex);
		return nullptr;
	}

	const float DeckWorldZ = Intersection.BaseZ + Style->LayoutParams.IntersectionDeckZBiasCm;
	const FTransform ActorInv = Owner->GetActorTransform().Inverse();
	const int32 NumVerts = Intersection.BoundaryPolygonWorld.Num();

	TArray<FVector> Vertices;
	TArray<FVector> Normals;
	TArray<FVector2D> UV0;
	TArray<FLinearColor> Colors;
	TArray<FProcMeshTangent> Tangents;
	Vertices.Reserve(NumVerts);
	Normals.Init(FVector::UpVector, NumVerts);
	UV0.Reserve(NumVerts);
	Colors.Init(FLinearColor::White, NumVerts);
	Tangents.Init(FProcMeshTangent(1.0f, 0.0f, 0.0f), NumVerts);

	for (const FVector& WorldPt : Intersection.BoundaryPolygonWorld)
	{
		const FVector BiasedWorld(WorldPt.X, WorldPt.Y, DeckWorldZ);
		Vertices.Add(ActorInv.TransformPosition(BiasedWorld));
		UV0.Add(FVector2D(WorldPt.X * 0.01f, WorldPt.Y * 0.01f));
	}

	UProceduralMeshComponent* ProcMesh = NewObject<UProceduralMeshComponent>(Owner, NAME_None, RF_Transient);
	ProcMesh->SetMobility(EComponentMobility::Movable);
	ProcMesh->SetupAttachment(RootComp);
	ProcMesh->bUseComplexAsSimpleCollision = true;
	ProcMesh->CreateMeshSection_LinearColor(0, Vertices, Triangles, Normals, UV0, Colors, Tangents, true);
	ProcMesh->SetCastShadow(false);

	if (UMaterialInterface* DeckMat = Style->BaseMesh.IntersectionAsphaltMaterial.Get())
	{
		ProcMesh->SetMaterial(0, DeckMat);
	}
	else if (UMaterialInterface* FallbackMat = Style->BaseMesh.AsphaltMarkingMaterial.Get())
	{
		ProcMesh->SetMaterial(0, FallbackMat);
	}

	Owner->AddInstanceComponent(ProcMesh);
	ProcMesh->RegisterComponent();
	InOutAllGeneratedComponents.Add(ProcMesh);

	// 沿每个圆角过渡段铺设固定截面转角路缘石（确保外侧缘石在路口外侧且内缘紧贴沥青）
	if (UStaticMesh* CurbMesh = Style->BaseMesh.Curb_1m.Get())
	{
		float CurbSign = 1.0f, CurbScaleY = 1.0f, CurbShiftCm = 0.0f;
		ComputeAlignedCurbSplineFit(CurbMesh, Style->LayoutParams.CurbWidthCm, CurbSign, CurbScaleY, CurbShiftCm);
		for (const FIntersectionCornerArc& Arc : Intersection.CornerArcs)
		{
			if (Arc.ArcPoints.Num() < 2)
			{
				continue;
			}
			for (int32 i = 0; i < Arc.ArcPoints.Num() - 1; ++i)
			{
				const FVector RawP0 = Arc.ArcPoints[i];
				const FVector RawP1 = Arc.ArcPoints[i + 1];
				const FVector SegDir = (RawP1 - RawP0).GetSafeNormal();
				const float SegLenCm = FMath::Max(10.0f, FVector::Dist(RawP0, RawP1));
				// 检查路段右向相对路口中心的点积，确保 Curb 正面朝内、厚度向外
				const FVector MidRight = FVector::CrossProduct(FVector::UpVector, SegDir).GetSafeNormal();
				const FVector MidToOutside = ((RawP0 + RawP1) * 0.5f - Intersection.CenterPos).GetSafeNormal2D();
				const bool bFlipDirection = (FVector::DotProduct(MidRight, MidToOutside) * CurbSign) < 0.0f;
				const FVector OutwardShift = MidToOutside * CurbShiftCm;
				const FVector P0 = RawP0 + OutwardShift;
				const FVector P1 = RawP1 + OutwardShift;

				USplineMeshComponent* CornerCurb = bFlipDirection
					? SpawnConfiguredSplineMesh(Owner, RootComp, CurbMesh, nullptr, P1, -SegDir * SegLenCm, P0, -SegDir * SegLenCm, FVector2D(CurbScaleY, 1.0f), false, true)
					: SpawnConfiguredSplineMesh(Owner, RootComp, CurbMesh, nullptr, P0, SegDir * SegLenCm, P1, SegDir * SegLenCm, FVector2D(CurbScaleY, 1.0f), false, true);

				if (CornerCurb)
				{
					InOutAllGeneratedComponents.Add(CornerCurb);
				}
			}
		}
	}

	return ProcMesh;
}

UProceduralMeshComponent* FRoadBaseMeshBuilder::BuildTransitionDeck(
	AActor* Owner,
	USceneComponent* RootComp,
	const FRoadTransitionTopology& Transition,
	const URoadProceduralStyleDataAsset* Style,
	TArray<TObjectPtr<UActorComponent>>& InOutAllGeneratedComponents)
{
	if (!Owner || !RootComp || !Style || Transition.Samples.Num() < 2 || Transition.TotalWidthCm <= 1.0f)
	{
		return nullptr;
	}

	const bool bInvertV = Style->BaseMesh.AsphaltStrip_1m
		? FRoadMarkingCPDDriver::DetectAsphaltStripInvertV(Style->BaseMesh.AsphaltStrip_1m.Get())
		: false;
	const auto EncodeV = [bInvertV](const float LogicalV) -> float
	{
		return bInvertV ? (1.0f - LogicalV) : LogicalV;
	};
	const float VRight = EncodeV(0.0f);
	const float VLeft = EncodeV(1.0f);

	const bool bHasDivider = (Transition.StartDividerVMin >= 0.0f) && (Transition.EndDividerVMin >= 0.0f);
	const float StartDivV = bHasDivider ? 0.5f * (Transition.StartDividerVMin + Transition.StartDividerVMax) : 0.5f;
	const float EndDivV = bHasDivider ? 0.5f * (Transition.EndDividerVMin + Transition.EndDividerVMax) : 0.5f;
	const float StartHalfSpanCm = bHasDivider
		? FMath::Max(11.0f, 0.5f * (Transition.StartDividerVMax - Transition.StartDividerVMin) * Transition.TotalWidthCm)
		: 11.0f;
	const float EndHalfSpanCm = bHasDivider
		? FMath::Max(11.0f, 0.5f * (Transition.EndDividerVMax - Transition.EndDividerVMin) * Transition.TotalWidthCm)
		: 11.0f;

	const float HalfWidthCm = Transition.TotalWidthCm * 0.5f;
	const FTransform ActorInv = Owner->GetActorTransform().Inverse();
	const int32 NumSamples = Transition.Samples.Num();

	// 统一条带绕序：每行 [Right(Base+0), Left(Base+1)] 沿 +Forward 推进时，UE 左手系正面朝 +Z 须满足 Cross2D < 0
	auto EmitStripTriangles = [](TArray<int32>& OutTriangles, const int32 Base, const int32 Next)
	{
		OutTriangles.Add(Base + 1);
		OutTriangles.Add(Base + 0);
		OutTriangles.Add(Next + 1);

		OutTriangles.Add(Next + 1);
		OutTriangles.Add(Base + 0);
		OutTriangles.Add(Next + 0);
	};

	// 1. 过渡段沥青底板（均匀线性 UV，无缝衔接红蓝两端沥青骨料及两侧 12cm 路缘白边线）
	TArray<FVector> Vertices;
	TArray<FVector> Normals;
	TArray<FVector2D> UV0;
	TArray<FLinearColor> Colors;
	TArray<FProcMeshTangent> Tangents;
	TArray<int32> Triangles;

	Vertices.Reserve(NumSamples * 2);
	Normals.Reserve(NumSamples * 2);
	UV0.Reserve(NumSamples * 2);
	Colors.Init(FLinearColor::White, NumSamples * 2);
	Tangents.Reserve(NumSamples * 2);
	Triangles.Reserve((NumSamples - 1) * 6);

	for (int32 i = 0; i < NumSamples; ++i)
	{
		const FRoadSplineSample& Sample = Transition.Samples[i];
		const float Alpha = (Transition.TotalLengthM > KINDA_SMALL_NUMBER)
			? FMath::Clamp(Sample.AccumDistM / Transition.TotalLengthM, 0.0f, 1.0f)
			: (static_cast<float>(i) / static_cast<float>(NumSamples - 1));

		const FVector WorldRightPos = Sample.WorldPos + Sample.Right * HalfWidthCm;
		const FVector WorldLeftPos = Sample.WorldPos - Sample.Right * HalfWidthCm;

		Vertices.Add(ActorInv.TransformPosition(WorldRightPos));
		Vertices.Add(ActorInv.TransformPosition(WorldLeftPos));

		const FVector LocalUp = ActorInv.TransformVectorNoScale(Sample.Up).GetSafeNormal(UE_SMALL_NUMBER, FVector::UpVector);
		Normals.Add(LocalUp);
		Normals.Add(LocalUp);

		const FVector LocalFwd = ActorInv.TransformVectorNoScale(Sample.Forward).GetSafeNormal(UE_SMALL_NUMBER, FVector::ForwardVector);
		const FProcMeshTangent RowTangent(LocalFwd, false);
		Tangents.Add(RowTangent);
		Tangents.Add(RowTangent);

		UV0.Add(FVector2D(Alpha, VRight));
		UV0.Add(FVector2D(Alpha, VLeft));

		if (i + 1 < NumSamples)
		{
			EmitStripTriangles(Triangles, i * 2, (i + 1) * 2);
		}
	}

	UProceduralMeshComponent* ProcMesh = NewObject<UProceduralMeshComponent>(Owner, NAME_None, RF_Transient);
	ProcMesh->SetMobility(EComponentMobility::Movable);
	ProcMesh->SetupAttachment(RootComp);
	ProcMesh->bUseComplexAsSimpleCollision = true;
	ProcMesh->CreateMeshSection_LinearColor(0, Vertices, Triangles, Normals, UV0, Colors, Tangents, true);
	ProcMesh->SetCastShadow(false);

	UMaterialInterface* MarkingMat = Style->BaseMesh.AsphaltMarkingMaterial.Get();
	if (MarkingMat)
	{
		ProcMesh->SetMaterial(0, MarkingMat);

		FRoadMarkingCPDValues TransCPD;
		TransCPD.Values[FRoadMarkingCPDValues::CPD_TotalWidthCm] = Transition.TotalWidthCm;
		TransCPD.Values[FRoadMarkingCPDValues::CPD_SlotCount] = 1.0f;
		TransCPD.Values[FRoadMarkingCPDValues::CPD_DividerVMin] = -1.0f;
		TransCPD.Values[FRoadMarkingCPDValues::CPD_DividerVMax] = -1.0f;
		TransCPD.Values[FRoadMarkingCPDValues::CPD_StartStopLineVMin] = -1.0f;
		TransCPD.Values[FRoadMarkingCPDValues::CPD_StartStopLineVMax] = -1.0f;
		TransCPD.Values[FRoadMarkingCPDValues::CPD_EndStopLineVMin] = -1.0f;
		TransCPD.Values[FRoadMarkingCPDValues::CPD_EndStopLineVMax] = -1.0f;
		TransCPD.Values[FRoadMarkingCPDValues::CPD_SegmentLengthM] = Transition.TotalLengthM;
		FRoadMarkingCPDDriver::ApplyToSplineMeshChunk(ProcMesh, TransCPD, 0.0f, Transition.TotalLengthM);
	}
	else if (UMaterialInterface* FallbackMat = Style->BaseMesh.IntersectionAsphaltMaterial.Get())
	{
		ProcMesh->SetMaterial(0, FallbackMat);
	}

	Owner->AddInstanceComponent(ProcMesh);
	ProcMesh->RegisterComponent();
	InOutAllGeneratedComponents.Add(ProcMesh);

	// 复用既有的 M_Road_Asphalt_Param（零新资产依赖）在过渡段路面叠加恒定物理宽度的 S 曲线双黄线与白色分合流引导虚线
	if (MarkingMat && Transition.TotalLengthM > 0.5f)
	{
		struct FRibbonMeshBuffer
		{
			TArray<FVector> Verts;
			TArray<FVector> Normals;
			TArray<FVector2D> UVs;
			TArray<FLinearColor> Colors;
			TArray<FProcMeshTangent> Tangents;
			TArray<int32> Tris;
		};

		auto AppendPolylineRibbon = [&ActorInv, &EmitStripTriangles](
			FRibbonMeshBuffer& Buf,
			const TArray<FVector>& CenterPts,
			const TArray<FVector>& Ups,
			const FVector& StartRoadFwd,
			const FVector& EndRoadFwd,
			const float HalfStripeWidthCm,
			const float ConstantUVY)
		{
			const int32 Count = CenterPts.Num();
			if (Count < 2)
			{
				return;
			}

			const int32 BaseVertexOffset = Buf.Verts.Num();
			for (int32 i = 0; i < Count; ++i)
			{
				FVector Tan;
				if (i == 0)
				{
					Tan = StartRoadFwd;
				}
				else if (i == Count - 1)
				{
					Tan = EndRoadFwd;
				}
				else
				{
					Tan = (CenterPts[i + 1] - CenterPts[i - 1]).GetSafeNormal();
				}
				if (Tan.IsNearlyZero())
				{
					Tan = (i + 1 < Count) ? (CenterPts[i + 1] - CenterPts[i]).GetSafeNormal() : (CenterPts[i] - CenterPts[i - 1]).GetSafeNormal();
				}
				if (Tan.IsNearlyZero())
				{
					Tan = StartRoadFwd;
				}

				const FVector Up = Ups.IsValidIndex(i) ? Ups[i] : FVector::UpVector;
				const FVector Right = FVector::CrossProduct(Up, Tan).GetSafeNormal(UE_SMALL_NUMBER, FVector::RightVector);

				const FVector WorldR = CenterPts[i] + Right * HalfStripeWidthCm;
				const FVector WorldL = CenterPts[i] - Right * HalfStripeWidthCm;

				Buf.Verts.Add(ActorInv.TransformPosition(WorldR));
				Buf.Verts.Add(ActorInv.TransformPosition(WorldL));

				const FVector LocalUp = ActorInv.TransformVectorNoScale(Up).GetSafeNormal(UE_SMALL_NUMBER, FVector::UpVector);
				Buf.Normals.Add(LocalUp);
				Buf.Normals.Add(LocalUp);

				const FVector LocalTan = ActorInv.TransformVectorNoScale(Tan).GetSafeNormal(UE_SMALL_NUMBER, FVector::ForwardVector);
				const FProcMeshTangent RowTan(LocalTan, false);
				Buf.Tangents.Add(RowTan);
				Buf.Tangents.Add(RowTan);

				const float UVal = static_cast<float>(i) / static_cast<float>(Count - 1);
				Buf.UVs.Add(FVector2D(UVal, ConstantUVY));
				Buf.UVs.Add(FVector2D(UVal, ConstantUVY));
				Buf.Colors.Add(FLinearColor::White);
				Buf.Colors.Add(FLinearColor::White);

				if (i + 1 < Count)
				{
					const int32 RowBase = BaseVertexOffset + i * 2;
					EmitStripTriangles(Buf.Tris, RowBase, RowBase + 2);
				}
			}
		};

		auto SpawnMarkingRibbonComponent = [Owner, RootComp, MarkingMat, &Transition, &InOutAllGeneratedComponents](
			const FRibbonMeshBuffer& Buf,
			const bool bYellowDivider)
		{
			if (Buf.Verts.IsEmpty() || Buf.Tris.IsEmpty())
			{
				return;
			}
			UProceduralMeshComponent* RibbonComp = NewObject<UProceduralMeshComponent>(Owner, NAME_None, RF_Transient);
			RibbonComp->SetMobility(EComponentMobility::Movable);
			RibbonComp->SetupAttachment(RootComp);
			RibbonComp->bUseComplexAsSimpleCollision = false;
			RibbonComp->SetCollisionEnabled(ECollisionEnabled::NoCollision);
			RibbonComp->CreateMeshSection_LinearColor(0, Buf.Verts, Buf.Tris, Buf.Normals, Buf.UVs, Buf.Colors, Buf.Tangents, false);
			RibbonComp->SetCastShadow(false);
			RibbonComp->SetMaterial(0, MarkingMat);

			FRoadMarkingCPDValues StripeCPD;
			StripeCPD.Values[FRoadMarkingCPDValues::CPD_TotalWidthCm] = 100.0f;
			StripeCPD.Values[FRoadMarkingCPDValues::CPD_SlotCount] = 1.0f;
			StripeCPD.Values[FRoadMarkingCPDValues::CPD_DividerVMin] = bYellowDivider ? 0.5f : -1.0f;
			StripeCPD.Values[FRoadMarkingCPDValues::CPD_DividerVMax] = bYellowDivider ? 0.5f : -1.0f;
			StripeCPD.Values[FRoadMarkingCPDValues::CPD_StartStopLineVMin] = -1.0f;
			StripeCPD.Values[FRoadMarkingCPDValues::CPD_StartStopLineVMax] = -1.0f;
			StripeCPD.Values[FRoadMarkingCPDValues::CPD_EndStopLineVMin] = -1.0f;
			StripeCPD.Values[FRoadMarkingCPDValues::CPD_EndStopLineVMax] = -1.0f;
			StripeCPD.Values[FRoadMarkingCPDValues::CPD_SegmentLengthM] = Transition.TotalLengthM;
			FRoadMarkingCPDDriver::ApplyToSplineMeshChunk(RibbonComp, StripeCPD, 0.0f, Transition.TotalLengthM);

			Owner->AddInstanceComponent(RibbonComp);
			RibbonComp->RegisterComponent();
			InOutAllGeneratedComponents.Add(RibbonComp);
		};

		const FVector StartRoadFwd = Transition.Samples[0].Forward;
		const FVector EndRoadFwd = Transition.Samples.Last().Forward;

		// 2. 平滑 S 曲线双黄线（单行道自动跳过）
		if (bHasDivider)
		{
			const int32 DivSteps = FMath::Clamp(FMath::CeilToInt(Transition.TotalLengthM * 2.0f), 12, 48);
			TArray<FVector> RightYellowCenters;
			TArray<FVector> LeftYellowCenters;
			TArray<FVector> YellowUps;
			RightYellowCenters.Reserve(DivSteps + 1);
			LeftYellowCenters.Reserve(DivSteps + 1);
			YellowUps.Reserve(DivSteps + 1);

			for (int32 s = 0; s <= DivSteps; ++s)
			{
				const float Alpha = static_cast<float>(s) / static_cast<float>(DivSteps);
				const float ArcM = Alpha * Transition.TotalLengthM;
				FVector Pos, Fwd, Right, Up;
				if (!FRoadGraphTopologyExtractor::SampleSplineAtArcLengthM(Transition.Samples, ArcM, Pos, Fwd, Right, Up))
				{
					continue;
				}
				const float SmoothAlpha = FMath::SmoothStep(0.0f, 1.0f, Alpha);
				const float CurDivV = FMath::Lerp(StartDivV, EndDivV, SmoothAlpha);
				const float CurHalfSpanCm = FMath::Lerp(StartHalfSpanCm, EndHalfSpanCm, SmoothAlpha);
				const float CenterRightOffsetCm = (0.5f - CurDivV) * Transition.TotalWidthCm;
				const FVector RaisedPos = Pos + Up * 0.55f;

				RightYellowCenters.Add(RaisedPos + Right * (CenterRightOffsetCm + CurHalfSpanCm));
				LeftYellowCenters.Add(RaisedPos + Right * (CenterRightOffsetCm - CurHalfSpanCm));
				YellowUps.Add(Up);
			}

			FRibbonMeshBuffer YellowBuf;
			const float YellowUVY = EncodeV(0.39f); // totalWidthCm=100, divV=0.5 时黄线 A 正中心 (yCm=39cm)
			AppendPolylineRibbon(YellowBuf, RightYellowCenters, YellowUps, StartRoadFwd, EndRoadFwd, 5.0f, YellowUVY);
			AppendPolylineRibbon(YellowBuf, LeftYellowCenters, YellowUps, StartRoadFwd, EndRoadFwd, 5.0f, YellowUVY);
			SpawnMarkingRibbonComponent(YellowBuf, true);
		}

		// 3. 同向车道分合流白色引导虚线
		TArray<FRoadLaneSlotProjection> StartProjs, EndProjs;
		float DummyWidth = 0.0f, DummyDivMin = -1.0f, DummyDivMax = -1.0f;
		FRoadGraphTopologyExtractor::ComputeLaneProjections(Transition.StartProfile, StartProjs, DummyWidth, DummyDivMin, DummyDivMax);
		FRoadGraphTopologyExtractor::ComputeLaneProjections(Transition.EndProfile, EndProjs, DummyWidth, DummyDivMin, DummyDivMax);

		struct FTransitionGuideLine
		{
			float StartV = 0.0f;
			float EndV = 0.0f;
		};
		TArray<FTransitionGuideLine> GuideLines;

		auto CollectGuideLinesForDirection = [&GuideLines](
			TConstArrayView<FRoadLaneSlotProjection> SProjs,
			TConstArrayView<FRoadLaneSlotProjection> EProjs,
			const EZoneLaneDirection Dir)
		{
			TArray<const FRoadLaneSlotProjection*> SLanes;
			TArray<const FRoadLaneSlotProjection*> ELanes;
			for (const FRoadLaneSlotProjection& P : SProjs)
			{
				if (P.Direction == Dir)
				{
					SLanes.Add(&P);
				}
			}
			for (const FRoadLaneSlotProjection& P : EProjs)
			{
				if (P.Direction == Dir)
				{
					ELanes.Add(&P);
				}
			}
			if (SLanes.IsEmpty() || ELanes.IsEmpty())
			{
				return;
			}

			auto BuildSpanAndBounds = [](const TArray<const FRoadLaneSlotProjection*>& Lanes, float& OutMinV, float& OutMaxV, TArray<float>& OutBounds)
			{
				OutMinV = Lanes[0]->VMin;
				OutMaxV = Lanes.Last()->VMax;
				OutBounds.Reset(FMath::Max(0, Lanes.Num() - 1));
				for (int32 i = 0; i + 1 < Lanes.Num(); ++i)
				{
					OutBounds.Add(Lanes[i]->VMax);
				}
			};

			float SMin = 0.0f, SMax = 0.0f, EMin = 0.0f, EMax = 0.0f;
			TArray<float> SBounds, EBounds;
			BuildSpanAndBounds(SLanes, SMin, SMax, SBounds);
			BuildSpanAndBounds(ELanes, EMin, EMax, EBounds);

			const int32 MaxBounds = FMath::Max(SBounds.Num(), EBounds.Num());
			if (MaxBounds == 0)
			{
				return;
			}

			// 靠 V=0 路缘侧从 V=0 向中心对齐；靠 V=1 路缘侧从 V=1 向中心倒序对齐，新增/裁撤车道自然从近双黄线侧分合流
			const bool bAnchorNearVZero = (SMin <= (1.0f - SMax));
			for (int32 k = 0; k < MaxBounds; ++k)
			{
				FTransitionGuideLine Line;
				if (bAnchorNearVZero)
				{
					Line.StartV = SBounds.IsValidIndex(k) ? SBounds[k] : SMax;
					Line.EndV = EBounds.IsValidIndex(k) ? EBounds[k] : EMax;
				}
				else
				{
					const int32 SIdx = SBounds.Num() - 1 - k;
					const int32 EIdx = EBounds.Num() - 1 - k;
					Line.StartV = SBounds.IsValidIndex(SIdx) ? SBounds[SIdx] : SMin;
					Line.EndV = EBounds.IsValidIndex(EIdx) ? EBounds[EIdx] : EMin;
				}
				GuideLines.Add(Line);
			}
		};

		CollectGuideLinesForDirection(StartProjs, EndProjs, EZoneLaneDirection::Forward);
		CollectGuideLinesForDirection(StartProjs, EndProjs, EZoneLaneDirection::Backward);

		if (GuideLines.Num() > 0)
		{
			FRibbonMeshBuffer DashBuf;
			const float WhiteUVY = EncodeV(0.15f); // totalWidthCm=100 时左侧 12cm 白边线正中心 (yCm=15cm)
			constexpr float DashLenM = 1.6f;
			constexpr float GapLenM = 1.4f;
			constexpr float PeriodM = DashLenM + GapLenM;
			constexpr float StartMarginM = 0.4f;
			constexpr float EndMarginM = 0.4f;
			constexpr int32 SubStepsPerDash = 4;

			for (const FTransitionGuideLine& Line : GuideLines)
			{
				for (float DashStartM = StartMarginM; DashStartM < Transition.TotalLengthM - EndMarginM; DashStartM += PeriodM)
				{
					const float DashEndM = FMath::Min(DashStartM + DashLenM, Transition.TotalLengthM - EndMarginM);
					if (DashEndM - DashStartM < 0.35f)
					{
						continue;
					}

					TArray<FVector> DashPts;
					TArray<FVector> DashUps;
					FVector FirstTan = StartRoadFwd;
					FVector LastTan = EndRoadFwd;
					bool bHasFirstTan = false;

					for (int32 Sub = 0; Sub <= SubStepsPerDash; ++Sub)
					{
						const float LocalT = static_cast<float>(Sub) / static_cast<float>(SubStepsPerDash);
						const float ArcM = FMath::Lerp(DashStartM, DashEndM, LocalT);
						const float Alpha = FMath::Clamp(ArcM / Transition.TotalLengthM, 0.0f, 1.0f);
						const float SmoothAlpha = FMath::SmoothStep(0.0f, 1.0f, Alpha);
						const float CurV = FMath::Lerp(Line.StartV, Line.EndV, SmoothAlpha);

						if (bHasDivider)
						{
							const float CurDivV = FMath::Lerp(StartDivV, EndDivV, SmoothAlpha);
							const float CurHalfSpanCm = FMath::Lerp(StartHalfSpanCm, EndHalfSpanCm, SmoothAlpha);
							if (FMath::Abs(CurV - CurDivV) * Transition.TotalWidthCm < (CurHalfSpanCm + 14.0f))
							{
								continue;
							}
						}

						FVector Pos, Fwd, Right, Up;
						if (!FRoadGraphTopologyExtractor::SampleSplineAtArcLengthM(Transition.Samples, ArcM, Pos, Fwd, Right, Up))
						{
							continue;
						}
						if (!bHasFirstTan)
						{
							FirstTan = Fwd;
							bHasFirstTan = true;
						}
						LastTan = Fwd;

						const float RightOffsetCm = (0.5f - CurV) * Transition.TotalWidthCm;
						DashPts.Add(Pos + Right * RightOffsetCm + Up * 0.65f);
						DashUps.Add(Up);
					}

					if (DashPts.Num() >= 2)
					{
						const FVector SegStartTan = (DashPts[1] - DashPts[0]).GetSafeNormal(UE_SMALL_NUMBER, FirstTan);
						const FVector SegEndTan = (DashPts.Last() - DashPts[DashPts.Num() - 2]).GetSafeNormal(UE_SMALL_NUMBER, LastTan);
						AppendPolylineRibbon(DashBuf, DashPts, DashUps, SegStartTan, SegEndTan, 5.5f, WhiteUVY);
					}
				}
			}

			SpawnMarkingRibbonComponent(DashBuf, false);
		}
	}

	// 两侧路缘石 / 人行道或高架护栏保持与红蓝两段无缝连续
	FRoadSegmentBuiltComponents DummyBuilt;
	if (!Transition.bIsElevated)
	{
		if (UStaticMesh* CurbMesh = Style->BaseMesh.Curb_1m.Get())
		{
			float CurbSign = 1.0f, CurbScaleY = 1.0f, CurbShiftCm = 0.0f;
			ComputeAlignedCurbSplineFit(CurbMesh, Style->LayoutParams.CurbWidthCm, CurbSign, CurbScaleY, CurbShiftCm);
			const float AlignedOffsetCm = HalfWidthCm + CurbShiftCm;
			BuildSideStripSplineMeshes(Owner, RootComp, CurbMesh, Transition.Samples, +AlignedOffsetCm, CurbSign, true, {}, DummyBuilt, InOutAllGeneratedComponents, CurbScaleY);
			BuildSideStripSplineMeshes(Owner, RootComp, CurbMesh, Transition.Samples, -AlignedOffsetCm, CurbSign, true, {}, DummyBuilt, InOutAllGeneratedComponents, CurbScaleY);
		}
		if (UStaticMesh* SidewalkMesh = Style->BaseMesh.Sidewalk_1m.Get())
		{
			const float SidewalkSign = DetectSideProfileOutwardSign(SidewalkMesh);
			const float OffsetCm = HalfWidthCm + Style->LayoutParams.CurbWidthCm;
			BuildSideStripSplineMeshes(Owner, RootComp, SidewalkMesh, Transition.Samples, +OffsetCm, SidewalkSign, true, {}, DummyBuilt, InOutAllGeneratedComponents);
			BuildSideStripSplineMeshes(Owner, RootComp, SidewalkMesh, Transition.Samples, -OffsetCm, SidewalkSign, true, {}, DummyBuilt, InOutAllGeneratedComponents);
		}
	}
	else if (UStaticMesh* GuardrailMesh = Style->BaseMesh.ElevatedGuardrail_1m.Get())
	{
		const float RailSign = DetectSideProfileOutwardSign(GuardrailMesh);
		BuildSideStripSplineMeshes(Owner, RootComp, GuardrailMesh, Transition.Samples, +HalfWidthCm, RailSign, true, {}, DummyBuilt, InOutAllGeneratedComponents);
		BuildSideStripSplineMeshes(Owner, RootComp, GuardrailMesh, Transition.Samples, -HalfWidthCm, RailSign, true, {}, DummyBuilt, InOutAllGeneratedComponents);
	}

	return ProcMesh;
}
