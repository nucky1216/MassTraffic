#include "RoadProceduralGen/RoadsideDistrictAssembler.h"

#include "Components/InstancedStaticMeshComponent.h"
#include "Engine/CollisionProfile.h"
#include "Engine/StaticMesh.h"
#include "GameFramework/Actor.h"
#include "HAL/IConsoleManager.h"
#include "Math/RandomStream.h"
#include "ProfilingDebugging/CpuProfilerTrace.h"
#include "RoadProceduralGen/RoadGraphTopologyExtractor.h"

static TAutoConsoleVariable<int32> CVarRoadsideDistrictEnable(
	TEXT("r.Traffic.RoadProcedural.DistrictEnable"),
	1,
	TEXT("L4 沿路建筑与街景程序化生成开关 (1=启用, 0=禁用)"),
	ECVF_Default);

namespace
{
	struct FPlacedLotFootprint
	{
		FVector Center = FVector::ZeroVector;
		float RadiusCm = 500.0f;
	};

	float GetMeshGroundSnapOffsetZ(const UStaticMesh* Mesh, const float ScaleZ)
	{
		if (!Mesh)
		{
			return 0.0f;
		}
		const FBox Box = Mesh->GetBoundingBox();
		if (!Box.IsValid)
		{
			return 0.0f;
		}
		return static_cast<float>(-Box.Min.Z) * ScaleZ;
	}

	float ComputeNormalizedHeightScale(const UStaticMesh* Mesh, const float TargetHeightCm)
	{
		if (!Mesh || TargetHeightCm <= 10.0f)
		{
			return 1.0f;
		}
		const FBox Box = Mesh->GetBoundingBox();
		if (!Box.IsValid)
		{
			return 1.0f;
		}
		const float RawHeightCm = static_cast<float>(Box.GetSize().Z);
		if (RawHeightCm <= 10.0f)
		{
			return 1.0f;
		}
		return FMath::Clamp(TargetHeightCm / RawHeightCm, 0.22f, 2.5f);
	}

	/** 根据路灯包围盒重心偏移自动识别单臂挑臂方向，使灯头始终伸向道路中心(-SideDir) */
	FQuat ComputeStreetLampInwardQuat(const UStaticMesh* LampMesh, const FVector& SideDir, const FVector& UpDir)
	{
		if (LampMesh)
		{
			const FBox Box = LampMesh->GetBoundingBox();
			if (Box.IsValid)
			{
				const FVector Center = Box.GetCenter();
				const double AbsX = FMath::Abs(Center.X);
				const double AbsY = FMath::Abs(Center.Y);
				if (AbsY > AbsX && AbsY > 12.0)
				{
					// 挑臂沿 +Y 时需让 +Y -> -SideDir；沿 -Y 时需让 +Y -> +SideDir
					return (Center.Y > 0.0)
						? FRotationMatrix::MakeFromYZ(-SideDir, UpDir).ToQuat()
						: FRotationMatrix::MakeFromYZ(SideDir, UpDir).ToQuat();
				}
				if (AbsX > 12.0 && Center.X > 0.0)
				{
					// 挑臂沿 +X 时需让 +X -> -SideDir
					return FRotationMatrix::MakeFromXZ(-SideDir, UpDir).ToQuat();
				}
			}
		}
		// 默认与既有 SM_Prop_StreetLamp_Single 一致：挑臂沿 -X，使 +X -> +SideDir 则 -X 朝向道路中心
		return FRotationMatrix::MakeFromXZ(SideDir, UpDir).ToQuat();
	}

	float ComputeNormalizedTreeScale(const UStaticMesh* TreeMesh, const float TargetHeightCm)
	{
		return ComputeNormalizedHeightScale(TreeMesh, TargetHeightCm);
	}

	float ComputeMeshSidewalkTopZ(const URoadProceduralStyleDataAsset* Style)
	{
		if (!Style || !Style->BaseMesh.Sidewalk_1m)
		{
			return 0.0f;
		}
		const FBox Box = Style->BaseMesh.Sidewalk_1m->GetBoundingBox();
		return Box.IsValid ? FMath::Clamp(static_cast<float>(Box.Max.Z), 0.0f, 30.0f) : 0.0f;
	}

	FQuat ComputeBenchRoadAlignedQuat(const UStaticMesh* BenchMesh, const FVector& TangentDir, const FVector& ToRoadDir, const FVector& UpDir)
	{
		if (BenchMesh)
		{
			const FBox Box = BenchMesh->GetBoundingBox();
			if (Box.IsValid && Box.GetSize().Y > Box.GetSize().X * 1.15)
			{
				// 长椅长度沿本地 Y 轴时，让 +Y 沿道路切线排布
				return FRotationMatrix::MakeFromYZ(TangentDir, UpDir).ToQuat();
			}
		}
		// 默认长椅长度沿本地 X 轴，+Y 面向道路
		return FRotationMatrix::MakeFromYZ(ToRoadDir, UpDir).ToQuat();
	}

	/** 根据公交站亭包围盒主轴自动对齐道路：CitySample SM_CTY_BusStop 沿 Y 轴延展且 +X 朝前开口；旧款沿 X 轴延展且 +Y 朝前 */
	FQuat ComputeBusShelterRoadAlignedQuat(const UStaticMesh* ShelterMesh, const FVector& ToRoadDir, const FVector& UpDir)
	{
		if (ShelterMesh)
		{
			const FBox Box = ShelterMesh->GetBoundingBox();
			if (Box.IsValid && Box.GetSize().Y > Box.GetSize().X * 1.3)
			{
				return FRotationMatrix::MakeFromXZ(ToRoadDir, UpDir).ToQuat();
			}
		}
		return FRotationMatrix::MakeFromYZ(ToRoadDir, UpDir).ToQuat();
	}

	void AddDistrictMeshInstance(
		AActor* Owner,
		USceneComponent* RootComp,
		UStaticMesh* Mesh,
		const FTransform& WorldTransform,
		const bool bEnableCollision,
		const bool bCastShadow,
		FRoadsideDistrictISMSet& InOutSet,
		TArray<TObjectPtr<UActorComponent>>& InOutAllGeneratedComponents);

	const FModularRealisticBuildingKit* PickRealisticBuildingKit(
		const TArray<FModularRealisticBuildingKit>& Kits,
		FRandomStream& Rng)
	{
		TArray<const FModularRealisticBuildingKit*, TInlineAllocator<8>> ValidKits;
		for (const FModularRealisticBuildingKit& Kit : Kits)
		{
			if (Kit.IsValidKit())
			{
				ValidKits.Add(&Kit);
			}
		}
		if (ValidKits.IsEmpty())
		{
			return nullptr;
		}
		return ValidKits[Rng.RandRange(0, ValidKits.Num() - 1)];
	}

	/**
	 * 基于 CitySample 实测坐标系（+X 朝外、Wall 沿 -Y 延展、CornerEx 占 [-ArmX,0]x[0,+ArmY]）
	 * 零接缝拼装 1-3 层写实模块化建筑 + 混凝土退界底板 + 封顶平屋顶 + 屋顶空调/楼梯间/排风设备。
	 */
	bool BuildRealisticCitySampleBuilding(
		AActor* Owner,
		USceneComponent* RootComp,
		const FRoadsideDistrictStyle& DistStyle,
		const FModularRealisticBuildingKit& Kit,
		const FVector& LotCenter,
		const FVector& ToRoadDir,
		const FVector& UpDir,
		const int32 RequestedMaxFloors,
		const bool bIndustrialStyle,
		FRandomStream& Rng,
		FRoadsideDistrictISMSet& InOutSet,
		TArray<TObjectPtr<UActorComponent>>& InOutAllGeneratedComponents)
	{
		if (!Kit.IsValidKit())
		{
			return false;
		}

		const FVector BldgUp = UpDir.GetSafeNormal();
		const FVector BldgFront = ToRoadDir.GetSafeNormal();
		const FVector BldgRight = FVector::CrossProduct(BldgUp, BldgFront).GetSafeNormal();
		const FQuat BaseRot = FRotationMatrix::MakeFromXZ(BldgFront, BldgUp).ToQuat();

		const FQuat Rot0 = BaseRot;
		const FQuat Rot90 = BaseRot * FQuat(FVector::UpVector, HALF_PI);
		const FQuat Rot180 = BaseRot * FQuat(FVector::UpVector, PI);
		const FQuat Rot270 = BaseRot * FQuat(FVector::UpVector, PI + HALF_PI);

		const float S = FMath::Clamp(Kit.KitScale, 0.3f, 1.5f);
		const FVector ScaleVec(S, S, S);
		const float BayW = FMath::Max(50.0f, Kit.BayWidthCm) * S;
		const bool bHasCorners = (Kit.L1_CornerEx != nullptr);
		const float ArmX = bHasCorners ? (Kit.CornerArmXCm * S) : 0.0f;
		const float ArmY = bHasCorners ? (Kit.CornerArmYCm * S) : 0.0f;

		const int32 BaysW = Rng.RandRange(FMath::Min(Kit.MinBaysW, Kit.MaxBaysW), FMath::Max(Kit.MinBaysW, Kit.MaxBaysW));
		const int32 BaysD = Rng.RandRange(FMath::Min(Kit.MinBaysD, Kit.MaxBaysD), FMath::Max(Kit.MinBaysD, Kit.MaxBaysD));

		const float TotalW = ArmX + ArmY + static_cast<float>(BaysW) * BayW;
		const float TotalD = ArmX + ArmY + static_cast<float>(BaysD) * BayW;
		const float HalfW = TotalW * 0.5f;
		const float HalfD = TotalD * 0.5f;

		auto ToWorld = [&](const float LocalX, const float LocalY, const float LocalZ) -> FVector
		{
			return LotCenter + BldgFront * LocalX + BldgRight * LocalY + BldgUp * LocalZ;
		};

		// 1. 建筑底部写实混凝土退界广场垫板（替换卡通亮绿草坪底板，顶面贴齐 Z≈0.5cm）
		if (UStaticMesh* PlazaMesh = DistStyle.Plot_Plaza_10x10.Get())
		{
			const FVector PlazaScale((TotalD + 150.0f) / 1000.0f, (TotalW + 150.0f) / 1000.0f, 1.0f);
			const FBox PlazaBox = PlazaMesh->GetBoundingBox();
			const float TopOffsetZ = PlazaBox.IsValid ? static_cast<float>(-PlazaBox.Max.Z + 0.5) : -14.0f;
			AddDistrictMeshInstance(Owner, RootComp, PlazaMesh,
				FTransform(BaseRot, ToWorld(0.0f, 0.0f, TopOffsetZ), PlazaScale),
				true, false, InOutSet, InOutAllGeneratedComponents);
		}

		// 2. 确定层数（严格遵守 1-3 层低矮街区视线净空红线）
		const int32 ClampedMax = FMath::Clamp(FMath::Min(RequestedMaxFloors, Kit.MaxFloors), 1, 3);
		const int32 ClampedMin = FMath::Clamp(Kit.MinFloors, 1, ClampedMax);
		const int32 MainFloors = Rng.RandRange(ClampedMin, ClampedMax);

		auto PickFromArray = [&](const TArray<TObjectPtr<UStaticMesh>>& Arr, UStaticMesh* Fallback) -> UStaticMesh*
		{
			if (Arr.Num() > 0)
			{
				UStaticMesh* Picked = Arr[Rng.RandRange(0, Arr.Num() - 1)].Get();
				if (Picked)
				{
					return Picked;
				}
			}
			return Fallback;
		};

		auto AssembleCitySampleLayer = [&](
			const float BaseZ,
			const TArray<TObjectPtr<UStaticMesh>>& Walls,
			const TArray<TObjectPtr<UStaticMesh>>& Entrances,
			UStaticMesh* CornerMesh,
			const bool bIsGroundFloor)
		{
			UStaticMesh* FallbackWall = (Walls.Num() > 0 && Walls[0]) ? Walls[0].Get() : Kit.L1_Walls[0].Get();

			if (CornerMesh)
			{
				AddDistrictMeshInstance(Owner, RootComp, CornerMesh, FTransform(Rot0, ToWorld(+HalfD, -HalfW, BaseZ), ScaleVec), true, true, InOutSet, InOutAllGeneratedComponents);
				AddDistrictMeshInstance(Owner, RootComp, CornerMesh, FTransform(Rot90, ToWorld(+HalfD, +HalfW, BaseZ), ScaleVec), true, true, InOutSet, InOutAllGeneratedComponents);
				AddDistrictMeshInstance(Owner, RootComp, CornerMesh, FTransform(Rot180, ToWorld(-HalfD, +HalfW, BaseZ), ScaleVec), true, true, InOutSet, InOutAllGeneratedComponents);
				AddDistrictMeshInstance(Owner, RootComp, CornerMesh, FTransform(Rot270, ToWorld(-HalfD, -HalfW, BaseZ), ScaleVec), true, true, InOutSet, InOutAllGeneratedComponents);
			}

			const int32 EntranceIdx = (bIsGroundFloor && BaysW > 0 && Entrances.Num() > 0) ? Rng.RandRange(0, BaysW - 1) : INDEX_NONE;

			// 前立面 (+HalfD, Rot0, 本地 -Y -> -BldgRight)
			for (int32 k = 0; k < BaysW; ++k)
			{
				const float Ly = (-HalfW + ArmY) + static_cast<float>(k + 1) * BayW;
				UStaticMesh* WallMesh = (k == EntranceIdx)
					? PickFromArray(Entrances, FallbackWall)
					: PickFromArray(Walls, FallbackWall);
				AddDistrictMeshInstance(Owner, RootComp, WallMesh, FTransform(Rot0, ToWorld(+HalfD, Ly, BaseZ), ScaleVec), true, true, InOutSet, InOutAllGeneratedComponents);
			}

			// 右立面 (+HalfW, Rot90, 本地 -Y -> +BldgFront)
			for (int32 k = 0; k < BaysD; ++k)
			{
				const float Lx = (-HalfD + ArmX) + static_cast<float>(k) * BayW;
				AddDistrictMeshInstance(Owner, RootComp, PickFromArray(Walls, FallbackWall), FTransform(Rot90, ToWorld(Lx, +HalfW, BaseZ), ScaleVec), true, true, InOutSet, InOutAllGeneratedComponents);
			}

			// 后立面 (-HalfD, Rot180, 本地 -Y -> +BldgRight)
			for (int32 k = 0; k < BaysW; ++k)
			{
				const float Ly = (-HalfW + ArmX) + static_cast<float>(k) * BayW;
				AddDistrictMeshInstance(Owner, RootComp, PickFromArray(Walls, FallbackWall), FTransform(Rot180, ToWorld(-HalfD, Ly, BaseZ), ScaleVec), true, true, InOutSet, InOutAllGeneratedComponents);
			}

			// 左立面 (-HalfW, Rot270, 本地 -Y -> -BldgFront)
			for (int32 k = 0; k < BaysD; ++k)
			{
				const float Lx = (-HalfD + ArmY) + static_cast<float>(k + 1) * BayW;
				AddDistrictMeshInstance(Owner, RootComp, PickFromArray(Walls, FallbackWall), FTransform(Rot270, ToWorld(Lx, -HalfW, BaseZ), ScaleVec), true, true, InOutSet, InOutAllGeneratedComponents);
			}
		};

		// 3. 逐层叠装 L1 -> L2 -> L3
		float CurZ = 0.0f;
		AssembleCitySampleLayer(CurZ, Kit.L1_Walls, Kit.L1_Entrances, Kit.L1_CornerEx.Get(), true);
		CurZ += Kit.L1HeightCm * S;

		for (int32 fl = 1; fl < MainFloors; ++fl)
		{
			const bool bUseTopCrownLayer = (!Kit.bL3IsParapetCrown && fl == MainFloors - 1 && Kit.L3_Walls.Num() > 0);
			const TArray<TObjectPtr<UStaticMesh>>& LayerWalls = bUseTopCrownLayer
				? Kit.L3_Walls
				: (Kit.L2_Walls.Num() > 0 ? Kit.L2_Walls : Kit.L1_Walls);
			UStaticMesh* LayerCorner = bUseTopCrownLayer
				? (Kit.L3_CornerEx ? Kit.L3_CornerEx.Get() : Kit.L2_CornerEx.Get())
				: (Kit.L2_CornerEx ? Kit.L2_CornerEx.Get() : Kit.L1_CornerEx.Get());
			const float LayerH = bUseTopCrownLayer ? Kit.L3HeightCm : Kit.L2HeightCm;

			AssembleCitySampleLayer(CurZ, LayerWalls, TArray<TObjectPtr<UStaticMesh>>(), LayerCorner, false);
			CurZ += LayerH * S;
		}

		const float MainRoofZ = CurZ;
		if (Kit.bL3IsParapetCrown && Kit.L3_Walls.Num() > 0)
		{
			AssembleCitySampleLayer(CurZ, Kit.L3_Walls, TArray<TObjectPtr<UStaticMesh>>(),
				Kit.L3_CornerEx ? Kit.L3_CornerEx.Get() : Kit.L2_CornerEx.Get(), false);
			CurZ += Kit.L3HeightCm * S;
		}

		// 4. 密闭写实混凝土平屋顶封板（内缩 18cm 防外墙穿插，女儿墙自然高出屋面形成真实压顶收口）
		const float RoofDeckSurfaceZ = Kit.bL3IsParapetCrown ? (MainRoofZ + 12.0f) : (MainRoofZ - 14.0f);
		if (UStaticMesh* RoofSlabMesh = DistStyle.Roof_FlatCapSlab ? DistStyle.Roof_FlatCapSlab.Get() : DistStyle.Plot_Plaza_10x10.Get())
		{
			const float RoofD = FMath::Max(200.0f, TotalD - 36.0f);
			const float RoofW = FMath::Max(200.0f, TotalW - 36.0f);
			const float SlabScaleZ = 0.50f;
			const FBox SlabBox = RoofSlabMesh->GetBoundingBox();
			const float SlabMaxZ = SlabBox.IsValid ? static_cast<float>(SlabBox.Max.Z) * SlabScaleZ : 7.25f;
			AddDistrictMeshInstance(Owner, RootComp, RoofSlabMesh,
				FTransform(BaseRot, ToWorld(0.0f, 0.0f, RoofDeckSurfaceZ - SlabMaxZ), FVector(RoofD / 1000.0f, RoofW / 1000.0f, SlabScaleZ)),
				true, true, InOutSet, InOutAllGeneratedComponents);
		}

		// 5. 屋顶写实设备点缀（空调外机 / 排风管件 / 屋顶楼梯间，确保 3/4 俯视丰富度）
		const float SafeHalfD = FMath::Max(60.0f, HalfD - 140.0f);
		const float SafeHalfW = FMath::Max(80.0f, HalfW - 150.0f);

		if (UStaticMesh* StairMesh = DistStyle.Roof_DoorStair.Get())
		{
			if (!bIndustrialStyle && TotalW >= 740.0f && TotalD >= 560.0f && Rng.FRand() < 0.55f)
			{
				const float StairScale = 0.66f;
				const float StairX = Rng.FRandRange(-SafeHalfD * 0.45f, SafeHalfD * 0.25f);
				const float StairY = Rng.FRandRange(-SafeHalfW * 0.55f, -SafeHalfW * 0.10f);
				const float StairZ = RoofDeckSurfaceZ + GetMeshGroundSnapOffsetZ(StairMesh, StairScale);
				AddDistrictMeshInstance(Owner, RootComp, StairMesh,
					FTransform(Rot0, ToWorld(StairX, StairY, StairZ), FVector(StairScale)),
					false, true, InOutSet, InOutAllGeneratedComponents);
			}
		}

		if (UStaticMesh* ACMesh = DistStyle.Roof_ACUnit.Get())
		{
			const int32 NumAC = bIndustrialStyle ? Rng.RandRange(2, 3) : Rng.RandRange(1, 2);
			const float ACScale = 0.85f;
			for (int32 i = 0; i < NumAC; ++i)
			{
				const float AcX = Rng.FRandRange(-SafeHalfD * 0.55f, SafeHalfD * 0.55f);
				const float AcY = FMath::Clamp(SafeHalfW * 0.20f + static_cast<float>(i) * 115.0f, -SafeHalfW, SafeHalfW);
				const float AcZ = RoofDeckSurfaceZ + GetMeshGroundSnapOffsetZ(ACMesh, ACScale);
				const FQuat AcRot = (i % 2 == 0) ? Rot0 : Rot90;
				AddDistrictMeshInstance(Owner, RootComp, ACMesh,
					FTransform(AcRot, ToWorld(AcX, AcY, AcZ), FVector(ACScale)),
					false, true, InOutSet, InOutAllGeneratedComponents);
			}
		}

		if (UStaticMesh* ExhaustMesh = DistStyle.Roof_Exhaust.Get())
		{
			const int32 NumExhaust = bIndustrialStyle ? 2 : (Rng.FRand() < 0.65f ? 1 : 0);
			const float ExScale = 0.85f;
			for (int32 i = 0; i < NumExhaust; ++i)
			{
				const float ExX = Rng.FRandRange(-SafeHalfD * 0.60f, SafeHalfD * 0.40f);
				const float ExY = Rng.FRandRange(-SafeHalfW * 0.65f, SafeHalfW * 0.45f);
				const float ExZ = RoofDeckSurfaceZ + GetMeshGroundSnapOffsetZ(ExhaustMesh, ExScale);
				AddDistrictMeshInstance(Owner, RootComp, ExhaustMesh,
					FTransform(Rot0, ToWorld(ExX, ExY, ExZ), FVector(ExScale)),
					false, true, InOutSet, InOutAllGeneratedComponents);
			}
		}

		return true;
	}

	UInstancedStaticMeshComponent* GetOrCreateDistrictISM(
		AActor* Owner,
		USceneComponent* RootComp,
		UStaticMesh* Mesh,
		const bool bEnableCollision,
		const bool bCastShadow,
		FRoadsideDistrictISMSet& InOutSet,
		TArray<TObjectPtr<UActorComponent>>& InOutAllGeneratedComponents)
	{
		if (!Owner || !RootComp || !Mesh)
		{
			return nullptr;
		}

		if (TObjectPtr<UInstancedStaticMeshComponent>* Existing = InOutSet.MeshToISM.Find(Mesh))
		{
			if (IsValid(Existing->Get()))
			{
				return Existing->Get();
			}
		}

		UInstancedStaticMeshComponent* ISM = NewObject<UInstancedStaticMeshComponent>(Owner, NAME_None, RF_Transient);
		ISM->SetMobility(EComponentMobility::Movable);
		ISM->SetupAttachment(RootComp);
		ISM->SetStaticMesh(Mesh);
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

		Owner->AddInstanceComponent(ISM);
		ISM->RegisterComponent();
		InOutSet.MeshToISM.Add(Mesh, ISM);
		InOutAllGeneratedComponents.Add(ISM);
		return ISM;
	}

	void AddDistrictMeshInstance(
		AActor* Owner,
		USceneComponent* RootComp,
		UStaticMesh* Mesh,
		const FTransform& WorldTransform,
		const bool bEnableCollision,
		const bool bCastShadow,
		FRoadsideDistrictISMSet& InOutSet,
		TArray<TObjectPtr<UActorComponent>>& InOutAllGeneratedComponents)
	{
		if (UInstancedStaticMeshComponent* ISM = GetOrCreateDistrictISM(
			Owner, RootComp, Mesh, bEnableCollision, bCastShadow, InOutSet, InOutAllGeneratedComponents))
		{
			ISM->AddInstance(WorldTransform, true);
		}
	}

	bool IsFootprintClearOfZonesAndLots(
		const FVector& CenterWorld,
		const FVector& TangentDir,
		const FVector& OutwardDir,
		const float HalfSpanCm,
		const float HalfDepthCm,
		const float ExtraClearanceCm,
		TConstArrayView<FRoadExclusionBox> ExclusionBoxes,
		TConstArrayView<FRoadSightlineKeepOutZone> SightlineZones,
		TConstArrayView<FPlacedLotFootprint> PlacedLots)
	{
		const FVector ProbePoints[5] = {
			CenterWorld,
			CenterWorld + TangentDir * HalfSpanCm + OutwardDir * HalfDepthCm,
			CenterWorld - TangentDir * HalfSpanCm + OutwardDir * HalfDepthCm,
			CenterWorld + TangentDir * HalfSpanCm - OutwardDir * HalfDepthCm,
			CenterWorld - TangentDir * HalfSpanCm - OutwardDir * HalfDepthCm
		};

		for (const FVector& Pt : ProbePoints)
		{
			for (const FRoadExclusionBox& Box : ExclusionBoxes)
			{
				// ExclusionBoxes 已由 ExportSpatialExclusionZones 预置了 ExtraSideMarginCm（默认 150cm），此处不再叠加外扩以免抵消 180cm 建筑退让线
				if (Box.WorldBounds.IsInsideXY(Pt))
				{
					return false;
				}
			}

			for (const FRoadSightlineKeepOutZone& Sight : SightlineZones)
			{
				if (FVector::Dist2D(Pt, Sight.StopLineCenter) < (Sight.KeepOutRadiusCm + ExtraClearanceCm))
				{
					return false;
				}
			}
		}

		// 采用主边半展作为地块互斥半径，防止斜对角半径过大误剔除 12m 步距下的相邻地块
		const float MyRadius = FMath::Max(HalfSpanCm, HalfDepthCm);
		for (const FPlacedLotFootprint& Other : PlacedLots)
		{
			if (FVector::Dist2D(CenterWorld, Other.Center) < (MyRadius + Other.RadiusCm + ExtraClearanceCm))
			{
				return false;
			}
		}

		return true;
	}

	bool IsPropPointClearOfSightlines(
		const FVector& WorldPos,
		const float PropRadiusCm,
		TConstArrayView<FRoadSightlineKeepOutZone> SightlineZones)
	{
		for (const FRoadSightlineKeepOutZone& Sight : SightlineZones)
		{
			if (FVector::Dist2D(WorldPos, Sight.StopLineCenter) < (Sight.KeepOutRadiusCm + PropRadiusCm))
			{
				return false;
			}
		}
		return true;
	}

	EProceduralLotOverrideKind ResolveLotKind(
		const FRoadsideDistrictBuildConfig& Config,
		const FIntPoint& LotKey,
		const int32 LotSeed,
		const FVector& LotCenter)
	{
		if (Config.LotOverrides)
		{
			if (const EProceduralLotOverrideKind* Override = Config.LotOverrides->Find(LotKey))
			{
				if (*Override != EProceduralLotOverrideKind::Auto)
				{
					return *Override;
				}
			}
		}

		switch (Config.DistrictTheme)
		{
		case EProceduralDistrictTheme::Residential:
			return EProceduralLotOverrideKind::ResidentialHouse;
		case EProceduralDistrictTheme::Commercial:
			return EProceduralLotOverrideKind::CommercialShop;
		case EProceduralDistrictTheme::Industrial:
			return EProceduralLotOverrideKind::IndustrialFactory;
		case EProceduralDistrictTheme::Mixed:
		default:
			break;
		}

		// Mixed 模式按 40m 大区块确定性分区，确保一条街成片语义统一且远景可辨
		const FIntPoint MacroCell(FMath::FloorToInt(LotCenter.X / 4000.0f), FMath::FloorToInt(LotCenter.Y / 4000.0f));
		const int32 MacroHash = ComputeDeterministicLotSeed(Config.DistrictSeed, MacroCell, 1);
		const int32 Roll = MacroHash % 100;
		if (Roll < 46)
		{
			return EProceduralLotOverrideKind::ResidentialHouse;
		}
		if (Roll < 78)
		{
			return EProceduralLotOverrideKind::CommercialShop;
		}
		if (Roll < 94)
		{
			return EProceduralLotOverrideKind::IndustrialFactory;
		}
		return ((LotSeed % 2) == 0) ? EProceduralLotOverrideKind::PocketPark : EProceduralLotOverrideKind::CivicApartment;
	}

	/** 沿矩形周长拼装单层 4m 模块化墙体（局部 +Y 严格朝外，X 跨度 [-200, 200]）。 */
	void AssemblePerimeterWallLayer(
		AActor* Owner,
		USceneComponent* RootComp,
		const FVector& CenterPos,
		const FVector& TangentDir,
		const FVector& ToRoadDir,
		const FVector& UpDir,
		const int32 BaysX,
		const int32 BaysY,
		const float LayerBaseZ,
		UStaticMesh* CornerMesh,
		const TFunctionRef<UStaticMesh*(int32 BayIdx, bool bIsFrontFace)>& PickWallMesh,
		FRoadsideDistrictISMSet& InOutSet,
		TArray<TObjectPtr<UActorComponent>>& InOutAllGeneratedComponents)
	{
		const float HalfSpanX = static_cast<float>(BaysX) * 200.0f;
		const float HalfSpanY = static_cast<float>(BaysY) * 200.0f;

		const FQuat FrontRot = FRotationMatrix::MakeFromYZ(ToRoadDir, UpDir).ToQuat();
		const FQuat BackRot = FRotationMatrix::MakeFromYZ(-ToRoadDir, UpDir).ToQuat();
		const FQuat RightRot = FRotationMatrix::MakeFromYZ(TangentDir, UpDir).ToQuat();
		const FQuat LeftRot = FRotationMatrix::MakeFromYZ(-TangentDir, UpDir).ToQuat();

		// 前/后立面沿 TangentDir 排布 BaysX 跨 (每跨 400cm)
		for (int32 bx = 0; bx < BaysX; ++bx)
		{
			const float OffsetX = -HalfSpanX + 200.0f + static_cast<float>(bx) * 400.0f;
			const FVector FrontPos = CenterPos + TangentDir * OffsetX + ToRoadDir * HalfSpanY + FVector(0.0f, 0.0f, LayerBaseZ);
			const FVector BackPos = CenterPos + TangentDir * OffsetX - ToRoadDir * HalfSpanY + FVector(0.0f, 0.0f, LayerBaseZ);

			AddDistrictMeshInstance(Owner, RootComp, PickWallMesh(bx, true), FTransform(FrontRot, FrontPos, FVector::OneVector), true, true, InOutSet, InOutAllGeneratedComponents);
			AddDistrictMeshInstance(Owner, RootComp, PickWallMesh(bx, false), FTransform(BackRot, BackPos, FVector::OneVector), true, true, InOutSet, InOutAllGeneratedComponents);
		}

		// 左/右立面沿 ToRoadDir 排布 BaysY 跨
		for (int32 by = 0; by < BaysY; ++by)
		{
			const float OffsetY = -HalfSpanY + 200.0f + static_cast<float>(by) * 400.0f;
			const FVector RightPos = CenterPos + TangentDir * HalfSpanX + ToRoadDir * OffsetY + FVector(0.0f, 0.0f, LayerBaseZ);
			const FVector LeftPos = CenterPos - TangentDir * HalfSpanX + ToRoadDir * OffsetY + FVector(0.0f, 0.0f, LayerBaseZ);

			AddDistrictMeshInstance(Owner, RootComp, PickWallMesh(by, false), FTransform(RightRot, RightPos, FVector::OneVector), true, true, InOutSet, InOutAllGeneratedComponents);
			AddDistrictMeshInstance(Owner, RootComp, PickWallMesh(by, false), FTransform(LeftRot, LeftPos, FVector::OneVector), true, true, InOutSet, InOutAllGeneratedComponents);
		}

		if (CornerMesh)
		{
			for (int32 sx = -1; sx <= 1; sx += 2)
			{
				for (int32 sy = -1; sy <= 1; sy += 2)
				{
					const FVector CornerPos = CenterPos
						+ TangentDir * (static_cast<float>(sx) * HalfSpanX)
						+ ToRoadDir * (static_cast<float>(sy) * HalfSpanY)
						+ FVector(0.0f, 0.0f, LayerBaseZ);
					AddDistrictMeshInstance(Owner, RootComp, CornerMesh, FTransform(FrontRot, CornerPos, FVector::OneVector), true, true, InOutSet, InOutAllGeneratedComponents);
				}
			}
		}
	}

	void BuildResidentialBuilding(
		AActor* Owner,
		USceneComponent* RootComp,
		const FRoadsideDistrictStyle& DistStyle,
		const FVector& LotCenter,
		const FVector& TangentDir,
		const FVector& ToRoadDir,
		const FVector& UpDir,
		const int32 MaxFloors,
		FRandomStream& Rng,
		FRoadsideDistrictISMSet& InOutSet,
		TArray<TObjectPtr<UActorComponent>>& InOutAllGeneratedComponents)
	{
		if (DistStyle.bPreferRealisticCitySampleBuildings)
		{
			if (const FModularRealisticBuildingKit* Kit = PickRealisticBuildingKit(DistStyle.RealisticResidentialKits, Rng))
			{
				if (BuildRealisticCitySampleBuilding(Owner, RootComp, DistStyle, *Kit, LotCenter, ToRoadDir, UpDir, MaxFloors, false, Rng, InOutSet, InOutAllGeneratedComponents))
				{
					return;
				}
			}
		}

		const int32 BaysX = Rng.RandRange(0, 1) == 0 ? 2 : 3; // 8m or 12m
		const int32 BaysY = 1; // 4m depth
		const int32 Floors = FMath::Clamp(Rng.RandRange(1, FMath::Min(2, MaxFloors)), 1, 2);
		const FQuat BaseRot = FRotationMatrix::MakeFromYZ(ToRoadDir, UpDir).ToQuat();

		if (DistStyle.Plot_Grass_10x10)
		{
			const FVector PlotScale(static_cast<float>(BaysX) * 0.44f, 0.72f, 1.0f);
			AddDistrictMeshInstance(Owner, RootComp, DistStyle.Plot_Grass_10x10.Get(),
				FTransform(BaseRot, LotCenter - FVector(0.0f, 0.0f, 1.5f), PlotScale), true, false, InOutSet, InOutAllGeneratedComponents);
		}

		for (int32 fl = 0; fl < Floors; ++fl)
		{
			const float BaseZ = static_cast<float>(fl) * 300.0f;
			const int32 DoorIdx = Rng.RandRange(0, BaysX - 1);
			AssemblePerimeterWallLayer(
				Owner, RootComp, LotCenter, TangentDir, ToRoadDir, UpDir,
				BaysX, BaysY, BaseZ,
				DistStyle.Res_CornerPillar_3m.Get(),
				[&](const int32 BayIdx, const bool bIsFront) -> UStaticMesh*
				{
					if (fl == 0 && bIsFront)
					{
						if (BayIdx == DoorIdx)
						{
							return DistStyle.Res_WallDoorPorch_4m.Get();
						}
						return (Rng.FRand() < 0.45f && DistStyle.Res_WallGarage_4m)
							? DistStyle.Res_WallGarage_4m.Get()
							: DistStyle.Res_WallWindow_4m.Get();
					}
					return (Rng.FRand() < 0.7f && DistStyle.Res_WallWindow_4m)
						? DistStyle.Res_WallWindow_4m.Get()
						: DistStyle.Res_WallPlain_4m.Get();
				},
				InOutSet, InOutAllGeneratedComponents);
		}

		// 红瓦屋顶 (Z = Floors * 300cm)
		const float RoofZ = static_cast<float>(Floors) * 300.0f;
		const float HalfSpanX = static_cast<float>(BaysX) * 200.0f;
		for (int32 bx = 0; bx < BaysX; ++bx)
		{
			const float OffsetX = -HalfSpanX + 200.0f + static_cast<float>(bx) * 400.0f;
			const FVector RoofPos = LotCenter + TangentDir * OffsetX + FVector(0.0f, 0.0f, RoofZ);
			const bool bUseHipEnd = ((bx == 0 || bx == BaysX - 1) && BaysX >= 3 && DistStyle.Res_RoofHipCorner_4m);
			UStaticMesh* RoofMesh = bUseHipEnd ? DistStyle.Res_RoofHipCorner_4m.Get() : DistStyle.Res_RoofGable_4m.Get();
			AddDistrictMeshInstance(Owner, RootComp, RoofMesh, FTransform(BaseRot, RoofPos, FVector::OneVector), true, true, InOutSet, InOutAllGeneratedComponents);
		}

		// 前院白栅栏院墙
		if (DistStyle.Res_FenceYard_4m)
		{
			const FVector FenceLineOffset = ToRoadDir * 330.0f;
			for (int32 bx = 0; bx < BaysX; ++bx)
			{
				if (bx == 0 && Rng.FRand() < 0.65f)
				{
					continue; // 留出车道/大门开口
				}
				const float OffsetX = -HalfSpanX + 200.0f + static_cast<float>(bx) * 400.0f;
				AddDistrictMeshInstance(Owner, RootComp, DistStyle.Res_FenceYard_4m.Get(),
					FTransform(BaseRot, LotCenter + TangentDir * OffsetX + FenceLineOffset, FVector::OneVector), true, true, InOutSet, InOutAllGeneratedComponents);
			}
		}
	}

	void BuildCommercialBuilding(
		AActor* Owner,
		USceneComponent* RootComp,
		const FRoadsideDistrictStyle& DistStyle,
		const FVector& LotCenter,
		const FVector& TangentDir,
		const FVector& ToRoadDir,
		const FVector& UpDir,
		const int32 MaxFloors,
		FRandomStream& Rng,
		FRoadsideDistrictISMSet& InOutSet,
		TArray<TObjectPtr<UActorComponent>>& InOutAllGeneratedComponents)
	{
		if (DistStyle.bPreferRealisticCitySampleBuildings)
		{
			if (const FModularRealisticBuildingKit* Kit = PickRealisticBuildingKit(DistStyle.RealisticCommercialKits, Rng))
			{
				if (BuildRealisticCitySampleBuilding(Owner, RootComp, DistStyle, *Kit, LotCenter, ToRoadDir, UpDir, MaxFloors, false, Rng, InOutSet, InOutAllGeneratedComponents))
				{
					return;
				}
			}
		}

		const int32 BaysX = Rng.RandRange(0, 1) == 0 ? 2 : 3;
		const int32 BaysY = 2; // 8m depth
		const int32 TotalFloors = FMath::Clamp(Rng.RandRange(1, MaxFloors), 1, 3);
		const FQuat BaseRot = FRotationMatrix::MakeFromYZ(ToRoadDir, UpDir).ToQuat();

		if (DistStyle.Plot_Plaza_10x10)
		{
			const FVector PlotScale(static_cast<float>(BaysX) * 0.44f, 0.96f, 1.0f);
			AddDistrictMeshInstance(Owner, RootComp, DistStyle.Plot_Plaza_10x10.Get(),
				FTransform(BaseRot, LotCenter - FVector(0.0f, 0.0f, 1.5f), PlotScale), true, false, InOutSet, InOutAllGeneratedComponents);
		}

		// 首层 (381cm): 底商橱窗 + 条纹雨篷 + 竖招
		const float HalfSpanX = static_cast<float>(BaysX) * 200.0f;
		const float HalfSpanY = static_cast<float>(BaysY) * 200.0f;
		AssemblePerimeterWallLayer(
			Owner, RootComp, LotCenter, TangentDir, ToRoadDir, UpDir,
			BaysX, BaysY, 0.0f,
			DistStyle.Com_ShopCorner_4m.Get(),
			[&](const int32, const bool bIsFront) -> UStaticMesh*
			{
				return (bIsFront || Rng.FRand() < 0.65f) ? DistStyle.Com_Shopfront_4m.Get() : DistStyle.Com_UpperFloor_4m.Get();
			},
			InOutSet, InOutAllGeneratedComponents);

		for (int32 bx = 0; bx < BaysX; ++bx)
		{
			const float OffsetX = -HalfSpanX + 200.0f + static_cast<float>(bx) * 400.0f;
			if (DistStyle.Com_AwningStriped_4m && Rng.FRand() < 0.85f)
			{
				const FVector AwningPos = LotCenter + TangentDir * OffsetX + ToRoadDir * HalfSpanY + FVector(0.0f, 0.0f, 305.0f);
				AddDistrictMeshInstance(Owner, RootComp, DistStyle.Com_AwningStriped_4m.Get(),
					FTransform(BaseRot, AwningPos, FVector::OneVector), false, true, InOutSet, InOutAllGeneratedComponents);
			}
		}

		if (DistStyle.Com_SignBlade)
		{
			const FVector BladePos = LotCenter + TangentDir * (-HalfSpanX + 20.0f) + ToRoadDir * HalfSpanY + FVector(0.0f, 0.0f, 315.0f);
			AddDistrictMeshInstance(Owner, RootComp, DistStyle.Com_SignBlade.Get(),
				FTransform(BaseRot, BladePos, FVector::OneVector), false, false, InOutSet, InOutAllGeneratedComponents);
		}

		// 上层 (每层 320cm)
		float CurZ = 381.0f;
		for (int32 fl = 1; fl < TotalFloors; ++fl)
		{
			AssemblePerimeterWallLayer(
				Owner, RootComp, LotCenter, TangentDir, ToRoadDir, UpDir,
				BaysX, BaysY, CurZ,
				DistStyle.Com_ShopCorner_4m.Get(),
				[&](const int32, const bool) -> UStaticMesh* { return DistStyle.Com_UpperFloor_4m.Get(); },
				InOutSet, InOutAllGeneratedComponents);

			if (DistStyle.Com_BalconyRail_4m && Rng.FRand() < 0.55f)
			{
				const float OffsetX = -HalfSpanX + 200.0f + static_cast<float>(Rng.RandRange(0, BaysX - 1)) * 400.0f;
				const FVector RailPos = LotCenter + TangentDir * OffsetX + ToRoadDir * HalfSpanY + FVector(0.0f, 0.0f, CurZ);
				AddDistrictMeshInstance(Owner, RootComp, DistStyle.Com_BalconyRail_4m.Get(),
					FTransform(BaseRot, RailPos, FVector::OneVector), false, true, InOutSet, InOutAllGeneratedComponents);
			}
			CurZ += 320.0f;
		}

		// 女儿墙平屋顶 (4m x 4m 网格) + 屋顶空调
		if (DistStyle.Com_ParapetRoof_4m)
		{
			for (int32 bx = 0; bx < BaysX; ++bx)
			{
				for (int32 by = 0; by < BaysY; ++by)
				{
					const float Ox = -HalfSpanX + 200.0f + static_cast<float>(bx) * 400.0f;
					const float Oy = -HalfSpanY + 200.0f + static_cast<float>(by) * 400.0f;
					const FVector CellPos = LotCenter + TangentDir * Ox + ToRoadDir * Oy + FVector(0.0f, 0.0f, CurZ);
					AddDistrictMeshInstance(Owner, RootComp, DistStyle.Com_ParapetRoof_4m.Get(),
						FTransform(BaseRot, CellPos, FVector::OneVector), true, true, InOutSet, InOutAllGeneratedComponents);
				}
			}
		}

		if (DistStyle.Com_RoofHVAC)
		{
			const FVector HvacPos = LotCenter + TangentDir * Rng.FRandRange(-150.0f, 150.0f) + FVector(0.0f, 0.0f, CurZ + 25.0f);
			AddDistrictMeshInstance(Owner, RootComp, DistStyle.Com_RoofHVAC.Get(),
				FTransform(BaseRot, HvacPos, FVector::OneVector), false, true, InOutSet, InOutAllGeneratedComponents);
		}
	}

	void BuildIndustrialBuilding(
		AActor* Owner,
		USceneComponent* RootComp,
		const FRoadsideDistrictStyle& DistStyle,
		const FVector& LotCenter,
		const FVector& TangentDir,
		const FVector& ToRoadDir,
		const FVector& UpDir,
		FRandomStream& Rng,
		FRoadsideDistrictISMSet& InOutSet,
		TArray<TObjectPtr<UActorComponent>>& InOutAllGeneratedComponents)
	{
		if (DistStyle.bPreferRealisticCitySampleBuildings)
		{
			if (const FModularRealisticBuildingKit* Kit = PickRealisticBuildingKit(DistStyle.RealisticIndustrialKits, Rng))
			{
				if (BuildRealisticCitySampleBuilding(Owner, RootComp, DistStyle, *Kit, LotCenter, ToRoadDir, UpDir, 2, true, Rng, InOutSet, InOutAllGeneratedComponents))
				{
					return;
				}
			}
		}

		const int32 BaysX = 2; // 8m
		const int32 BaysY = 2; // 8m
		const float HalfSpanX = 400.0f;
		const float HalfSpanY = 400.0f;
		const FQuat BaseRot = FRotationMatrix::MakeFromYZ(ToRoadDir, UpDir).ToQuat();

		if (DistStyle.Plot_Plaza_10x10)
		{
			AddDistrictMeshInstance(Owner, RootComp, DistStyle.Plot_Plaza_10x10.Get(),
				FTransform(BaseRot, LotCenter - FVector(0.0f, 0.0f, 1.5f), FVector(1.05f, 1.0f, 1.0f)), true, false, InOutSet, InOutAllGeneratedComponents);
		}

		const int32 DockIdx = Rng.RandRange(0, BaysX - 1);
		AssemblePerimeterWallLayer(
			Owner, RootComp, LotCenter, TangentDir, ToRoadDir, UpDir,
			BaysX, BaysY, 0.0f,
			nullptr,
			[&](const int32 BayIdx, const bool bIsFront) -> UStaticMesh*
			{
				if (bIsFront && BayIdx == DockIdx && DistStyle.Ind_LoadingBay_4m)
				{
					return DistStyle.Ind_LoadingBay_4m.Get();
				}
				return DistStyle.Ind_WallCorrugated_4m.Get();
			},
			InOutSet, InOutAllGeneratedComponents);

		// 锯齿天窗屋顶 (4m x 4m, Z = 450cm)
		if (DistStyle.Ind_SawtoothRoof_4m)
		{
			for (int32 bx = 0; bx < BaysX; ++bx)
			{
				for (int32 by = 0; by < BaysY; ++by)
				{
					const float Ox = -HalfSpanX + 200.0f + static_cast<float>(bx) * 400.0f;
					const float Oy = -HalfSpanY + 200.0f + static_cast<float>(by) * 400.0f;
					const FVector CellPos = LotCenter + TangentDir * Ox + ToRoadDir * Oy + FVector(0.0f, 0.0f, 450.0f);
					AddDistrictMeshInstance(Owner, RootComp, DistStyle.Ind_SawtoothRoof_4m.Get(),
						FTransform(BaseRot, CellPos, FVector::OneVector), true, true, InOutSet, InOutAllGeneratedComponents);
				}
			}
		}

		// 旁侧储罐或集装箱点缀
		if (DistStyle.Ind_StorageTank && Rng.FRand() < 0.6f)
		{
			const FVector TankPos = LotCenter + TangentDir * (HalfSpanX + 160.0f) - ToRoadDir * 150.0f;
			AddDistrictMeshInstance(Owner, RootComp, DistStyle.Ind_StorageTank.Get(),
				FTransform(BaseRot, TankPos, FVector::OneVector), true, true, InOutSet, InOutAllGeneratedComponents);
		}
		else if (DistStyle.Ind_ShippingContainer_6m)
		{
			const FVector ContPos = LotCenter + TangentDir * (HalfSpanX + 160.0f);
			const FQuat ContRot = FRotationMatrix::MakeFromXZ(ToRoadDir, UpDir).ToQuat();
			AddDistrictMeshInstance(Owner, RootComp, DistStyle.Ind_ShippingContainer_6m.Get(),
				FTransform(ContRot, ContPos, FVector::OneVector), true, true, InOutSet, InOutAllGeneratedComponents);
		}
	}

	void BuildCivicOrParkLot(
		AActor* Owner,
		USceneComponent* RootComp,
		const FRoadsideDistrictStyle& DistStyle,
		const EProceduralLotOverrideKind Kind,
		const FVector& LotCenter,
		const FVector& TangentDir,
		const FVector& ToRoadDir,
		const FVector& UpDir,
		FRandomStream& Rng,
		FRoadsideDistrictISMSet& InOutSet,
		TArray<TObjectPtr<UActorComponent>>& InOutAllGeneratedComponents)
	{
		const FQuat BaseRot = FRotationMatrix::MakeFromYZ(ToRoadDir, UpDir).ToQuat();

		if (Kind == EProceduralLotOverrideKind::EmptyPlaza)
		{
			if (DistStyle.Plot_Plaza_10x10)
			{
				AddDistrictMeshInstance(Owner, RootComp, DistStyle.Plot_Plaza_10x10.Get(),
					FTransform(BaseRot, LotCenter - FVector(0.0f, 0.0f, 1.5f), FVector(0.9f, 0.8f, 1.0f)), true, false, InOutSet, InOutAllGeneratedComponents);
			}
			return;
		}

		if (Kind == EProceduralLotOverrideKind::CivicApartment)
		{
			if (DistStyle.bPreferRealisticCitySampleBuildings)
			{
				if (const FModularRealisticBuildingKit* Kit = PickRealisticBuildingKit(DistStyle.RealisticResidentialKits, Rng))
				{
					if (BuildRealisticCitySampleBuilding(Owner, RootComp, DistStyle, *Kit, LotCenter, ToRoadDir, UpDir, 3, false, Rng, InOutSet, InOutAllGeneratedComponents))
					{
						return;
					}
				}
			}
			if (DistStyle.Civic_ApartmentBlock_8x8)
			{
				AddDistrictMeshInstance(Owner, RootComp, DistStyle.Civic_ApartmentBlock_8x8.Get(),
					FTransform(BaseRot, LotCenter, FVector::OneVector), true, true, InOutSet, InOutAllGeneratedComponents);
			}
			return;
		}

		if (Kind == EProceduralLotOverrideKind::CivicHospital || Kind == EProceduralLotOverrideKind::CivicSchool)
		{
			BuildCommercialBuilding(Owner, RootComp, DistStyle, LotCenter, TangentDir, ToRoadDir, UpDir, 2, Rng, InOutSet, InOutAllGeneratedComponents);
			UStaticMesh* GateMesh = (Kind == EProceduralLotOverrideKind::CivicHospital)
				? DistStyle.Civic_HospitalCanopy.Get()
				: DistStyle.Civic_SchoolGate.Get();
			if (GateMesh)
			{
				const FVector GatePos = LotCenter + ToRoadDir * 440.0f;
				AddDistrictMeshInstance(Owner, RootComp, GateMesh, FTransform(BaseRot, GatePos, FVector::OneVector), true, true, InOutSet, InOutAllGeneratedComponents);
			}
			return;
		}

		// PocketPark: 草坪 + 凉亭/喷泉 + 野餐桌 + 树木
		if (DistStyle.Plot_Grass_10x10)
		{
			AddDistrictMeshInstance(Owner, RootComp, DistStyle.Plot_Grass_10x10.Get(),
				FTransform(BaseRot, LotCenter - FVector(0.0f, 0.0f, 1.5f), FVector(0.9f, 0.85f, 1.0f)), true, false, InOutSet, InOutAllGeneratedComponents);
		}
		UStaticMesh* Centerpiece = (Rng.FRand() < 0.5f && DistStyle.Park_Fountain)
			? DistStyle.Park_Fountain.Get()
			: DistStyle.Park_Gazebo.Get();
		if (Centerpiece)
		{
			AddDistrictMeshInstance(Owner, RootComp, Centerpiece, FTransform(BaseRot, LotCenter, FVector::OneVector), true, true, InOutSet, InOutAllGeneratedComponents);
		}
		if (DistStyle.Park_PicnicTable)
		{
			AddDistrictMeshInstance(Owner, RootComp, DistStyle.Park_PicnicTable.Get(),
				FTransform(BaseRot, LotCenter + TangentDir * 240.0f + ToRoadDir * 120.0f, FVector::OneVector), true, true, InOutSet, InOutAllGeneratedComponents);
		}
		if (DistStyle.Foliage_StreetTree_Round)
		{
			const float TreeBaseScale = ComputeNormalizedTreeScale(DistStyle.Foliage_StreetTree_Round.Get(), 520.0f);
			const FVector ParkTreePos = LotCenter - TangentDir * 280.0f - ToRoadDir * 180.0f
				+ FVector(0.0f, 0.0f, GetMeshGroundSnapOffsetZ(DistStyle.Foliage_StreetTree_Round.Get(), TreeBaseScale));
			AddDistrictMeshInstance(Owner, RootComp, DistStyle.Foliage_StreetTree_Round.Get(),
				FTransform(BaseRot, ParkTreePos, FVector(TreeBaseScale)), false, false, InOutSet, InOutAllGeneratedComponents);
		}
		if (DistStyle.Prop_Bench)
		{
			const FQuat ParkBenchRot = ComputeBenchRoadAlignedQuat(DistStyle.Prop_Bench.Get(), TangentDir, ToRoadDir, UpDir);
			const FVector ParkBenchPos = LotCenter - TangentDir * 220.0f + ToRoadDir * 160.0f
				+ FVector(0.0f, 0.0f, GetMeshGroundSnapOffsetZ(DistStyle.Prop_Bench.Get(), 1.0f));
			AddDistrictMeshInstance(Owner, RootComp, DistStyle.Prop_Bench.Get(),
				FTransform(ParkBenchRot, ParkBenchPos, FVector::OneVector), false, true, InOutSet, InOutAllGeneratedComponents);
		}
	}
}

void FRoadsideDistrictISMSet::ClearAllInstances()
{
	for (TPair<TObjectPtr<UStaticMesh>, TObjectPtr<UInstancedStaticMeshComponent>>& Pair : MeshToISM)
	{
		if (IsValid(Pair.Value.Get()))
		{
			Pair.Value->ClearInstances();
		}
	}
}

void FRoadsideDistrictISMSet::ResetPointers()
{
	MeshToISM.Reset();
}

void FRoadsideDistrictAssembler::RebuildDistrict(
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
	TArray<FIntPoint>* OutGeneratedLotKeys)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(RoadProcedural_RebuildRoadsideDistrict);

	OutStats = FRoadsideDistrictStats();
	if (OutGeneratedLotKeys)
	{
		OutGeneratedLotKeys->Reset();
	}
	InOutSet.ClearAllInstances();

	if (!Owner || !RootComp || !Style || CVarRoadsideDistrictEnable.GetValueOnGameThread() == 0)
	{
		return;
	}

	const FRoadsideDistrictStyle& DistStyle = Style->RoadsideDistrict;
	const FRoadProceduralLayoutParams& Layout = Style->LayoutParams;
	const float LotStepM = FMath::Max(8.0f, Layout.LotStepSpacingCm * 0.01f);
	const float SidewalkEdgeDistOffsetCm = Layout.CurbWidthCm + Layout.SidewalkWidthCm;
	const float SidewalkTopZ = ComputeMeshSidewalkTopZ(Style);

	TArray<FPlacedLotFootprint> PlacedLots;
	TArray<FVector> PlacedLampsAndTrees;

	for (const FRoadSegmentTopology& Seg : Segments)
	{
		if (Seg.bIsElevated || Seg.Samples.Num() < 2 || Seg.TotalLengthM < 12.0f)
		{
			continue;
		}

		const float HalfRoadW = Seg.TotalWidthCm * 0.5f;
		const float StartClearM = (Seg.StartPolygonSnapIdx != INDEX_NONE) ? 9.5f : 5.0f;
		const float EndClearM = (Seg.EndPolygonSnapIdx != INDEX_NONE) ? 9.5f : 5.0f;

		// 1. 沿路双侧切分建筑地块并按两层确定性 Seed 拼装
		if (Config.bEnableBuildings && Seg.TotalLengthM > (StartClearM + EndClearM + 2.0f))
		{
			for (float ArcM = StartClearM + LotStepM * 0.5f; ArcM <= Seg.TotalLengthM - EndClearM - 3.0f; ArcM += LotStepM)
			{
				FVector CenterPos, Fwd, Right, Up;
				if (!FRoadGraphTopologyExtractor::SampleSplineAtArcLengthM(Seg.Samples, ArcM, CenterPos, Fwd, Right, Up))
				{
					continue;
				}

				for (int32 SideSign = -1; SideSign <= 1; SideSign += 2)
				{
					const FVector SideDir = Right * static_cast<float>(SideSign);
					const FVector ToRoadDir = -SideDir;
					const FVector TangentDir = Fwd;

					constexpr float DefaultLotHalfDepthCm = 420.0f;
					constexpr float DefaultLotHalfSpanCm = 520.0f;
					const float LotCenterOffsetCm = HalfRoadW + SidewalkEdgeDistOffsetCm + Layout.BuildingSetbackFromSidewalkCm + DefaultLotHalfDepthCm;
					const FVector LotCenter = CenterPos + SideDir * LotCenterOffsetCm;

					if (!IsFootprintClearOfZonesAndLots(
						LotCenter, TangentDir, ToRoadDir,
						DefaultLotHalfSpanCm, DefaultLotHalfDepthCm,
						40.0f,
						ExclusionBoxes, SightlineZones, PlacedLots))
					{
						++OutStats.SkippedByExclusionCount;
						continue;
					}

					const FIntPoint LotKey = QuantizeLotWorldXY(LotCenter);
					const int32 LotSeed = ComputeDeterministicLotSeed(Config.DistrictSeed, LotKey, SideSign);
					FRandomStream LotRng(LotSeed);

					const EProceduralLotOverrideKind Kind = ResolveLotKind(Config, LotKey, LotSeed, LotCenter);
					++OutStats.LotCount;
					if (OutGeneratedLotKeys)
					{
						OutGeneratedLotKeys->Add(LotKey);
					}

					FPlacedLotFootprint& Foot = PlacedLots.AddDefaulted_GetRef();
					Foot.Center = LotCenter;
					Foot.RadiusCm = FMath::Max(DefaultLotHalfSpanCm, DefaultLotHalfDepthCm);

					const bool bCanBuildRes = DistStyle.Res_WallWindow_4m != nullptr
						|| (DistStyle.bPreferRealisticCitySampleBuildings && DistStyle.RealisticResidentialKits.Num() > 0);
					const bool bCanBuildCom = DistStyle.Com_Shopfront_4m != nullptr
						|| (DistStyle.bPreferRealisticCitySampleBuildings && DistStyle.RealisticCommercialKits.Num() > 0);
					const bool bCanBuildInd = DistStyle.Ind_WallCorrugated_4m != nullptr
						|| (DistStyle.bPreferRealisticCitySampleBuildings && DistStyle.RealisticIndustrialKits.Num() > 0);

					if (Kind == EProceduralLotOverrideKind::ResidentialHouse && bCanBuildRes)
					{
						BuildResidentialBuilding(Owner, RootComp, DistStyle, LotCenter, TangentDir, ToRoadDir, Up, Config.MaxBuildingFloors, LotRng, InOutSet, InOutAllGeneratedComponents);
						++OutStats.BuildingCount;
						++OutStats.ResidentialCount;
					}
					else if (Kind == EProceduralLotOverrideKind::CommercialShop && bCanBuildCom)
					{
						BuildCommercialBuilding(Owner, RootComp, DistStyle, LotCenter, TangentDir, ToRoadDir, Up, Config.MaxBuildingFloors, LotRng, InOutSet, InOutAllGeneratedComponents);
						++OutStats.BuildingCount;
						++OutStats.CommercialCount;
					}
					else if (Kind == EProceduralLotOverrideKind::IndustrialFactory && bCanBuildInd)
					{
						BuildIndustrialBuilding(Owner, RootComp, DistStyle, LotCenter, TangentDir, ToRoadDir, Up, LotRng, InOutSet, InOutAllGeneratedComponents);
						++OutStats.BuildingCount;
						++OutStats.IndustrialCount;
					}
					else if (Kind == EProceduralLotOverrideKind::PocketPark
						|| Kind == EProceduralLotOverrideKind::CivicApartment
						|| Kind == EProceduralLotOverrideKind::CivicHospital
						|| Kind == EProceduralLotOverrideKind::CivicSchool
						|| Kind == EProceduralLotOverrideKind::EmptyPlaza)
					{
						BuildCivicOrParkLot(Owner, RootComp, DistStyle, Kind, LotCenter, TangentDir, ToRoadDir, Up, LotRng, InOutSet, InOutAllGeneratedComponents);
						if (Kind != EProceduralLotOverrideKind::EmptyPlaza)
						{
							++OutStats.CivicOrParkCount;
							if (Kind != EProceduralLotOverrideKind::PocketPark)
							{
								++OutStats.BuildingCount;
							}
						}
					}
				}
			}
		}

		// 2. 沿街人行道外缘设施（路灯 / 行道树 / 公交站亭）
		if (Config.bEnableStreetFurniture)
		{
			const float CurbPropOffsetCm = HalfRoadW + SidewalkEdgeDistOffsetCm - 38.0f;
			const float PropClearStartM = (Seg.StartPolygonSnapIdx != INDEX_NONE) ? 7.5f : 3.0f;
			const float PropClearEndM = (Seg.EndPolygonSnapIdx != INDEX_NONE) ? 7.5f : 3.0f;

			// 2a. 单臂路灯（自动识别挑臂方向朝向道路中心，按目标高度归一化并贴齐人行道顶面）
			if (DistStyle.Prop_StreetLamp_Single)
			{
				UStaticMesh* LampMesh = DistStyle.Prop_StreetLamp_Single.Get();
				const float LampScale = ComputeNormalizedHeightScale(LampMesh, Layout.StreetLampTargetHeightCm);
				const float LampZOffset = SidewalkTopZ + GetMeshGroundSnapOffsetZ(LampMesh, LampScale);
				const float LampStepM = FMath::Max(8.0f, Layout.StreetLampSpacingCm * 0.01f);
				for (float ArcM = PropClearStartM; ArcM <= Seg.TotalLengthM - PropClearEndM; ArcM += LampStepM)
				{
					FVector CenterPos, Fwd, Right, Up;
					if (!FRoadGraphTopologyExtractor::SampleSplineAtArcLengthM(Seg.Samples, ArcM, CenterPos, Fwd, Right, Up))
					{
						continue;
					}
					for (int32 SideSign = -1; SideSign <= 1; SideSign += 2)
					{
						const FVector SideDir = Right * static_cast<float>(SideSign);
						const FVector LampAnchor = CenterPos + SideDir * CurbPropOffsetCm;
						if (!IsPropPointClearOfSightlines(LampAnchor, 80.0f, SightlineZones))
						{
							continue;
						}
						const FQuat LampRot = ComputeStreetLampInwardQuat(LampMesh, SideDir, Up);
						const FVector LampWorldPos = LampAnchor + FVector(0.0f, 0.0f, LampZOffset);
						AddDistrictMeshInstance(Owner, RootComp, LampMesh,
							FTransform(LampRot, LampWorldPos, FVector(LampScale)), true, false, InOutSet, InOutAllGeneratedComponents);
						PlacedLampsAndTrees.Add(LampAnchor);
						++OutStats.StreetLampCount;
					}
				}
			}

			// 2b. 行道树 + 树池底座联动（AGENTS.md §4 严禁挡停止线/信号灯，自动归一化树高且强制 NoCollision & 无阴影）
			if (DistStyle.Foliage_StreetTree_Round || DistStyle.Foliage_StreetTree_Secondary || DistStyle.Foliage_PalmTree_WestCoast)
			{
				const float TreeStepM = FMath::Max(6.0f, Layout.StreetTreeSpacingCm * 0.01f);
				for (float ArcM = PropClearStartM + 5.0f; ArcM <= Seg.TotalLengthM - PropClearEndM - 2.0f; ArcM += TreeStepM)
				{
					FVector CenterPos, Fwd, Right, Up;
					if (!FRoadGraphTopologyExtractor::SampleSplineAtArcLengthM(Seg.Samples, ArcM, CenterPos, Fwd, Right, Up))
					{
						continue;
					}
					for (int32 SideSign = -1; SideSign <= 1; SideSign += 2)
					{
						const FVector SideDir = Right * static_cast<float>(SideSign);
						const FVector TreeBaseAnchor = CenterPos + SideDir * (CurbPropOffsetCm + 18.0f);
						if (!IsPropPointClearOfSightlines(TreeBaseAnchor, 180.0f, SightlineZones))
						{
							continue;
						}
						bool bTooCloseToLamp = false;
						for (const FVector& ExistingPos : PlacedLampsAndTrees)
						{
							if (FVector::Dist2D(TreeBaseAnchor, ExistingPos) < 350.0f)
							{
								bTooCloseToLamp = true;
								break;
							}
						}
						if (bTooCloseToLamp)
						{
							continue;
						}

						const FIntPoint TreeKey = QuantizeLotWorldXY(TreeBaseAnchor);
						const int32 TreeSeed = ComputeDeterministicLotSeed(Config.DistrictSeed, TreeKey, SideSign);
						FRandomStream TreeRng(TreeSeed);
						const float PickRoll = TreeRng.FRand();
						const bool bHasRealisticTreePair = DistStyle.bPreferRealisticCitySampleBuildings
							&& DistStyle.Foliage_StreetTree_Round != nullptr
							&& DistStyle.Foliage_StreetTree_Secondary != nullptr;
						UStaticMesh* TreeMesh = nullptr;
						if (bHasRealisticTreePair)
						{
							TreeMesh = (PickRoll < 0.50f)
								? DistStyle.Foliage_StreetTree_Round.Get()
								: DistStyle.Foliage_StreetTree_Secondary.Get();
						}
						else if (PickRoll < 0.30f && DistStyle.Foliage_PalmTree_WestCoast)
						{
							TreeMesh = DistStyle.Foliage_PalmTree_WestCoast.Get();
						}
						else if (PickRoll < 0.65f && DistStyle.Foliage_StreetTree_Secondary)
						{
							TreeMesh = DistStyle.Foliage_StreetTree_Secondary.Get();
						}
						else
						{
							TreeMesh = DistStyle.Foliage_StreetTree_Round
								? DistStyle.Foliage_StreetTree_Round.Get()
								: (DistStyle.Foliage_StreetTree_Secondary
									? DistStyle.Foliage_StreetTree_Secondary.Get()
									: DistStyle.Foliage_PalmTree_WestCoast.Get());
						}

						const float NormScale = ComputeNormalizedTreeScale(TreeMesh, Layout.StreetTreeTargetHeightCm);
						const float ScaleXY = NormScale * TreeRng.FRandRange(0.92f, 1.08f);
						const float ScaleZ = NormScale * TreeRng.FRandRange(0.90f, 1.10f);
						const FQuat TreeRot = FRotator(0.0f, TreeRng.FRandRange(0.0f, 360.0f), 0.0f).Quaternion();
						const FVector TreeWorldPos = TreeBaseAnchor + FVector(0.0f, 0.0f, SidewalkTopZ + GetMeshGroundSnapOffsetZ(TreeMesh, ScaleZ));
						AddDistrictMeshInstance(Owner, RootComp, TreeMesh,
							FTransform(TreeRot, TreeWorldPos, FVector(ScaleXY, ScaleXY, ScaleZ)), false, false, InOutSet, InOutAllGeneratedComponents);

						if (UStaticMesh* TreeBaseMesh = DistStyle.Prop_TreeBase.Get())
						{
							const FBox BaseBox = TreeBaseMesh->GetBoundingBox();
							const float MaxFootprintCm = FMath::Min(150.0f, Layout.SidewalkWidthCm * 0.78f);
							const float RawFootprint = BaseBox.IsValid
								? static_cast<float>(FMath::Max(BaseBox.GetSize().X, BaseBox.GetSize().Y))
								: 120.0f;
							const float BaseScaleXY = (RawFootprint > 10.0f && RawFootprint > MaxFootprintCm)
								? (MaxFootprintCm / RawFootprint)
								: 1.0f;
							const float BaseScaleZ = FMath::Min(1.0f, BaseScaleXY);
							const FQuat GrateRot = FRotationMatrix::MakeFromXZ(Fwd, Up).ToQuat();
							const FVector GratePos = TreeBaseAnchor
								+ FVector(0.0f, 0.0f, SidewalkTopZ + 0.5f + GetMeshGroundSnapOffsetZ(TreeBaseMesh, BaseScaleZ));
							AddDistrictMeshInstance(Owner, RootComp, TreeBaseMesh,
								FTransform(GrateRot, GratePos, FVector(BaseScaleXY, BaseScaleXY, BaseScaleZ)), false, false, InOutSet, InOutAllGeneratedComponents);
							++OutStats.TreeBaseCount;
						}

						PlacedLampsAndTrees.Add(TreeBaseAnchor);
						++OutStats.StreetTreeCount;
					}
				}
			}

			// 2c. 公交站亭联动（开启公交专用道或长直道路中段自动放置；自适应 CitySample 公交站亭轴向与人行道顶面贴地）
			const FRoadSegmentSpecialMasks* Masks = SpecialMasksBySplineSnap.Find(Seg.SnapshotIndex);
			const bool bHasBusLane = (Masks && Masks->BusLaneBits != 0);
			if (DistStyle.Prop_BusShelter && (bHasBusLane || Seg.TotalLengthM >= 36.0f))
			{
				const float MidArcM = Seg.TotalLengthM * 0.5f;
				FVector MidPos, MidFwd, MidRight, MidUp;
				if (FRoadGraphTopologyExtractor::SampleSplineAtArcLengthM(Seg.Samples, MidArcM, MidPos, MidFwd, MidRight, MidUp))
				{
					UStaticMesh* ShelterMesh = DistStyle.Prop_BusShelter.Get();
					const FBox ShelterBox = ShelterMesh->GetBoundingBox();
					const float ShelterHalfDepth = ShelterBox.IsValid
						? static_cast<float>(FMath::Min(ShelterBox.GetSize().X, ShelterBox.GetSize().Y)) * 0.5f
						: 50.0f;
					const float ShelterOffsetFromCenter = HalfRoadW + SidewalkEdgeDistOffsetCm - FMath::Clamp(ShelterHalfDepth + 12.0f, 45.0f, 85.0f);
					const FVector ShelterAnchor = MidPos + MidRight * ShelterOffsetFromCenter;
					if (IsPropPointClearOfSightlines(ShelterAnchor, 250.0f, SightlineZones))
					{
						const FQuat ShelterRot = ComputeBusShelterRoadAlignedQuat(ShelterMesh, -MidRight, MidUp);
						const FVector ShelterPos = ShelterAnchor + FVector(0.0f, 0.0f, SidewalkTopZ + GetMeshGroundSnapOffsetZ(ShelterMesh, 1.0f));
						AddDistrictMeshInstance(Owner, RootComp, ShelterMesh,
							FTransform(ShelterRot, ShelterPos, FVector::OneVector), true, true, InOutSet, InOutAllGeneratedComponents);
						PlacedLampsAndTrees.Add(ShelterAnchor);
						++OutStats.BusShelterCount;
					}
				}
			}

			// 2d. 沿街人行道休息长椅与分类垃圾箱（靠人行道外缘面向道路，严格避开视线净空与路灯/树池）
			if (DistStyle.Prop_Bench || DistStyle.Prop_TrashBin)
			{
				const float BenchStepM = FMath::Max(8.0f, Layout.StreetBenchSpacingCm * 0.01f);
				for (float ArcM = PropClearStartM + 7.5f; ArcM <= Seg.TotalLengthM - PropClearEndM - 3.0f; ArcM += BenchStepM)
				{
					FVector CenterPos, Fwd, Right, Up;
					if (!FRoadGraphTopologyExtractor::SampleSplineAtArcLengthM(Seg.Samples, ArcM, CenterPos, Fwd, Right, Up))
					{
						continue;
					}
					for (int32 SideSign = -1; SideSign <= 1; SideSign += 2)
					{
						const FVector SideDir = Right * static_cast<float>(SideSign);
						const FVector ToRoadDir = -SideDir;
						const FVector BenchAnchor = CenterPos + SideDir * (CurbPropOffsetCm + 10.0f);
						if (!IsPropPointClearOfSightlines(BenchAnchor, 150.0f, SightlineZones))
						{
							continue;
						}
						bool bTooCloseToExisting = false;
						for (const FVector& ExistingPos : PlacedLampsAndTrees)
						{
							if (FVector::Dist2D(BenchAnchor, ExistingPos) < 260.0f)
							{
								bTooCloseToExisting = true;
								break;
							}
						}
						if (bTooCloseToExisting)
						{
							continue;
						}

						float BenchHalfLenCm = 85.0f;
						if (UStaticMesh* BenchMesh = DistStyle.Prop_Bench.Get())
						{
							const FBox BenchBox = BenchMesh->GetBoundingBox();
							const float RawLen = BenchBox.IsValid
								? static_cast<float>(FMath::Max(BenchBox.GetSize().X, BenchBox.GetSize().Y))
								: 160.0f;
							const float BenchScale = (RawLen > 240.0f) ? (185.0f / RawLen) : ((RawLen > 10.0f && RawLen < 90.0f) ? (150.0f / RawLen) : 1.0f);
							BenchHalfLenCm = FMath::Clamp(RawLen * 0.5f * BenchScale, 55.0f, 115.0f);

							const FQuat BenchRot = ComputeBenchRoadAlignedQuat(BenchMesh, Fwd, ToRoadDir, Up);
							const FVector BenchWorldPos = BenchAnchor + FVector(0.0f, 0.0f, SidewalkTopZ + GetMeshGroundSnapOffsetZ(BenchMesh, BenchScale));
							AddDistrictMeshInstance(Owner, RootComp, BenchMesh,
								FTransform(BenchRot, BenchWorldPos, FVector(BenchScale)), false, true, InOutSet, InOutAllGeneratedComponents);
							PlacedLampsAndTrees.Add(BenchAnchor);
							++OutStats.BenchCount;
						}

						if (UStaticMesh* TrashMesh = DistStyle.Prop_TrashBin.Get())
						{
							const FVector TrashAnchor = BenchAnchor + Fwd * (BenchHalfLenCm + 48.0f);
							if (IsPropPointClearOfSightlines(TrashAnchor, 120.0f, SightlineZones))
							{
								const FBox TrashBox = TrashMesh->GetBoundingBox();
								const float RawH = TrashBox.IsValid ? static_cast<float>(TrashBox.GetSize().Z) : 95.0f;
								const float TrashScale = (RawH > 135.0f) ? (100.0f / RawH) : ((RawH > 10.0f && RawH < 50.0f) ? (85.0f / RawH) : 1.0f);
								const FQuat TrashRot = FRotationMatrix::MakeFromYZ(ToRoadDir, Up).ToQuat();
								const FVector TrashWorldPos = TrashAnchor + FVector(0.0f, 0.0f, SidewalkTopZ + GetMeshGroundSnapOffsetZ(TrashMesh, TrashScale));
								AddDistrictMeshInstance(Owner, RootComp, TrashMesh,
									FTransform(TrashRot, TrashWorldPos, FVector(TrashScale)), false, true, InOutSet, InOutAllGeneratedComponents);
								PlacedLampsAndTrees.Add(TrashAnchor);
								++OutStats.TrashBinCount;
							}
						}
					}
				}
			}
		}
	}
}
