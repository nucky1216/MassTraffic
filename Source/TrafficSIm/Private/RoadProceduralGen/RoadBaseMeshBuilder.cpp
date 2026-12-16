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
		TArray<TObjectPtr<UActorComponent>>& InOutAllGeneratedComponents)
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
				? SpawnConfiguredSplineMesh(Owner, RootComp, Mesh, nullptr, P0, Tan0, P1, Tan1, FVector2D(1.0f, 1.0f), false, bCastShadow)
				: SpawnConfiguredSplineMesh(Owner, RootComp, Mesh, nullptr, P1, -Tan1, P0, -Tan0, FVector2D(1.0f, 1.0f), false, bCastShadow);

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
			const float CurbSign = DetectSideProfileOutwardSign(CurbMesh);
			BuildSideStripSplineMeshes(Owner, RootComp, CurbMesh, Segment.Samples, +HalfWidthCm, CurbSign, true, CurbCutSkipWindowsM, OutBuiltSegment, InOutAllGeneratedComponents);
			BuildSideStripSplineMeshes(Owner, RootComp, CurbMesh, Segment.Samples, -HalfWidthCm, CurbSign, true, CurbCutSkipWindowsM, OutBuiltSegment, InOutAllGeneratedComponents);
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

	// 沿每个圆角过渡段铺设固定截面转角路缘石（确保外侧缘石在路口外侧）
	if (UStaticMesh* CurbMesh = Style->BaseMesh.Curb_1m.Get())
	{
		const float CurbSign = DetectSideProfileOutwardSign(CurbMesh);
		for (const FIntersectionCornerArc& Arc : Intersection.CornerArcs)
		{
			if (Arc.ArcPoints.Num() < 2)
			{
				continue;
			}
			for (int32 i = 0; i < Arc.ArcPoints.Num() - 1; ++i)
			{
				const FVector P0 = Arc.ArcPoints[i];
				const FVector P1 = Arc.ArcPoints[i + 1];
				const FVector SegDir = (P1 - P0).GetSafeNormal();
				const float SegLenCm = FMath::Max(10.0f, FVector::Dist(P0, P1));
				// 检查路段右向相对路口中心的点积，确保 Curb 正面朝内、厚度向外
				const FVector MidRight = FVector::CrossProduct(FVector::UpVector, SegDir).GetSafeNormal();
				const FVector MidToOutside = ((P0 + P1) * 0.5f - Intersection.CenterPos).GetSafeNormal2D();
				const bool bFlipDirection = (FVector::DotProduct(MidRight, MidToOutside) * CurbSign) < 0.0f;

				USplineMeshComponent* CornerCurb = bFlipDirection
					? SpawnConfiguredSplineMesh(Owner, RootComp, CurbMesh, nullptr, P1, -SegDir * SegLenCm, P0, -SegDir * SegLenCm, FVector2D(1.0f, 1.0f), false, true)
					: SpawnConfiguredSplineMesh(Owner, RootComp, CurbMesh, nullptr, P0, SegDir * SegLenCm, P1, SegDir * SegLenCm, FVector2D(1.0f, 1.0f), false, true);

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
	const float VRight = bInvertV ? 1.0f : 0.0f;
	const float VLeft = bInvertV ? 0.0f : 1.0f;

	const bool bHasDivider = (Transition.StartDividerVMin >= 0.0f) && (Transition.EndDividerVMin >= 0.0f);
	const float StartDivV = bHasDivider ? 0.5f * (Transition.StartDividerVMin + Transition.StartDividerVMax) : 0.5f;
	const float EndDivV = bHasDivider ? 0.5f * (Transition.EndDividerVMin + Transition.EndDividerVMax) : 0.5f;

	const float HalfWidthCm = Transition.TotalWidthCm * 0.5f;
	const FTransform ActorInv = Owner->GetActorTransform().Inverse();
	const int32 NumSamples = Transition.Samples.Num();

	TArray<FVector> Vertices;
	TArray<FVector> Normals;
	TArray<FVector2D> UV0;
	TArray<FLinearColor> Colors;
	TArray<FProcMeshTangent> Tangents;
	TArray<int32> Triangles;

	Vertices.Reserve(NumSamples * 3);
	Normals.Reserve(NumSamples * 3);
	UV0.Reserve(NumSamples * 3);
	Colors.Init(FLinearColor::White, NumSamples * 3);
	Tangents.Reserve(NumSamples * 3);
	Triangles.Reserve((NumSamples - 1) * 12);

	for (int32 i = 0; i < NumSamples; ++i)
	{
		const FRoadSplineSample& Sample = Transition.Samples[i];
		const float Alpha = (Transition.TotalLengthM > KINDA_SMALL_NUMBER)
			? FMath::Clamp(Sample.AccumDistM / Transition.TotalLengthM, 0.0f, 1.0f)
			: (static_cast<float>(i) / static_cast<float>(NumSamples - 1));
		const float SmoothAlpha = FMath::SmoothStep(0.0f, 1.0f, Alpha);
		const float CurDivV = FMath::Clamp(FMath::Lerp(StartDivV, EndDivV, SmoothAlpha), 0.08f, 0.92f);

		const FVector WorldRightPos = Sample.WorldPos + Sample.Right * HalfWidthCm;
		const FVector WorldDivPos = Sample.WorldPos + Sample.Right * ((0.5f - CurDivV) * Transition.TotalWidthCm);
		const FVector WorldLeftPos = Sample.WorldPos - Sample.Right * HalfWidthCm;

		Vertices.Add(ActorInv.TransformPosition(WorldRightPos));
		Vertices.Add(ActorInv.TransformPosition(WorldDivPos));
		Vertices.Add(ActorInv.TransformPosition(WorldLeftPos));

		const FVector LocalUp = ActorInv.TransformVectorNoScale(Sample.Up).GetSafeNormal(UE_SMALL_NUMBER, FVector::UpVector);
		Normals.Add(LocalUp);
		Normals.Add(LocalUp);
		Normals.Add(LocalUp);

		const FVector LocalFwd = ActorInv.TransformVectorNoScale(Sample.Forward).GetSafeNormal(UE_SMALL_NUMBER, FVector::ForwardVector);
		const FProcMeshTangent RowTangent(LocalFwd, false);
		Tangents.Add(RowTangent);
		Tangents.Add(RowTangent);
		Tangents.Add(RowTangent);

		UV0.Add(FVector2D(Alpha, VRight));
		UV0.Add(FVector2D(Alpha, 0.5f));
		UV0.Add(FVector2D(Alpha, VLeft));

		if (i + 1 < NumSamples)
		{
			const int32 Base = i * 3;
			const int32 Next = (i + 1) * 3;

			// 右半幅 [VRight(0), Mid(1)]，UE 左手系俯视顺时针正面朝 +Z
			Triangles.Add(Base + 1);
			Triangles.Add(Next + 1);
			Triangles.Add(Base + 0);

			Triangles.Add(Next + 1);
			Triangles.Add(Next + 0);
			Triangles.Add(Base + 0);

			// 左半幅 [Mid(1), VLeft(2)]
			Triangles.Add(Base + 2);
			Triangles.Add(Next + 2);
			Triangles.Add(Base + 1);

			Triangles.Add(Next + 2);
			Triangles.Add(Next + 1);
			Triangles.Add(Base + 1);
		}
	}

	UProceduralMeshComponent* ProcMesh = NewObject<UProceduralMeshComponent>(Owner, NAME_None, RF_Transient);
	ProcMesh->SetMobility(EComponentMobility::Movable);
	ProcMesh->SetupAttachment(RootComp);
	ProcMesh->bUseComplexAsSimpleCollision = true;
	ProcMesh->CreateMeshSection_LinearColor(0, Vertices, Triangles, Normals, UV0, Colors, Tangents, true);
	ProcMesh->SetCastShadow(false);

	if (UMaterialInterface* MarkingMat = Style->BaseMesh.AsphaltMarkingMaterial.Get())
	{
		ProcMesh->SetMaterial(0, MarkingMat);

		FRoadMarkingCPDValues TransCPD;
		TransCPD.Values[FRoadMarkingCPDValues::CPD_TotalWidthCm] = Transition.TotalWidthCm;
		TransCPD.Values[FRoadMarkingCPDValues::CPD_SlotCount] = bHasDivider ? 2.0f : 1.0f;
		TransCPD.Values[FRoadMarkingCPDValues::CPD_DividerVMin] = bHasDivider ? 0.5f : -1.0f;
		TransCPD.Values[FRoadMarkingCPDValues::CPD_DividerVMax] = bHasDivider ? 0.5f : -1.0f;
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

	// 两侧路缘石 / 人行道或高架护栏保持与红蓝两段无缝连续
	FRoadSegmentBuiltComponents DummyBuilt;
	if (!Transition.bIsElevated)
	{
		if (UStaticMesh* CurbMesh = Style->BaseMesh.Curb_1m.Get())
		{
			const float CurbSign = DetectSideProfileOutwardSign(CurbMesh);
			BuildSideStripSplineMeshes(Owner, RootComp, CurbMesh, Transition.Samples, +HalfWidthCm, CurbSign, true, {}, DummyBuilt, InOutAllGeneratedComponents);
			BuildSideStripSplineMeshes(Owner, RootComp, CurbMesh, Transition.Samples, -HalfWidthCm, CurbSign, true, {}, DummyBuilt, InOutAllGeneratedComponents);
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
