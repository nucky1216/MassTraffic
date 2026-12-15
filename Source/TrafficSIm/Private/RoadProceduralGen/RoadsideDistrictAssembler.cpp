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

		if (Kind == EProceduralLotOverrideKind::CivicApartment && DistStyle.Civic_ApartmentBlock_8x8)
		{
			AddDistrictMeshInstance(Owner, RootComp, DistStyle.Civic_ApartmentBlock_8x8.Get(),
				FTransform(BaseRot, LotCenter, FVector::OneVector), true, true, InOutSet, InOutAllGeneratedComponents);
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
			AddDistrictMeshInstance(Owner, RootComp, DistStyle.Foliage_StreetTree_Round.Get(),
				FTransform(BaseRot, LotCenter - TangentDir * 280.0f - ToRoadDir * 180.0f, FVector::OneVector), false, false, InOutSet, InOutAllGeneratedComponents);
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

					if (Kind == EProceduralLotOverrideKind::ResidentialHouse && DistStyle.Res_WallWindow_4m)
					{
						BuildResidentialBuilding(Owner, RootComp, DistStyle, LotCenter, TangentDir, ToRoadDir, Up, Config.MaxBuildingFloors, LotRng, InOutSet, InOutAllGeneratedComponents);
						++OutStats.BuildingCount;
						++OutStats.ResidentialCount;
					}
					else if (Kind == EProceduralLotOverrideKind::CommercialShop && DistStyle.Com_Shopfront_4m)
					{
						BuildCommercialBuilding(Owner, RootComp, DistStyle, LotCenter, TangentDir, ToRoadDir, Up, Config.MaxBuildingFloors, LotRng, InOutSet, InOutAllGeneratedComponents);
						++OutStats.BuildingCount;
						++OutStats.CommercialCount;
					}
					else if (Kind == EProceduralLotOverrideKind::IndustrialFactory && DistStyle.Ind_WallCorrugated_4m)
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

			// 2a. 单臂路灯（-X 朝向道路中心 -> MakeFromXZ(SideDir, Up)）
			if (DistStyle.Prop_StreetLamp_Single)
			{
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
						const FVector LampPos = CenterPos + SideDir * CurbPropOffsetCm;
						if (!IsPropPointClearOfSightlines(LampPos, 80.0f, SightlineZones))
						{
							continue;
						}
						const FQuat LampRot = FRotationMatrix::MakeFromXZ(SideDir, Up).ToQuat();
						AddDistrictMeshInstance(Owner, RootComp, DistStyle.Prop_StreetLamp_Single.Get(),
							FTransform(LampRot, LampPos, FVector::OneVector), true, false, InOutSet, InOutAllGeneratedComponents);
						PlacedLampsAndTrees.Add(LampPos);
						++OutStats.StreetLampCount;
					}
				}
			}

			// 2b. 行道树（AGENTS.md §4 严禁挡停止线/信号灯，强制 NoCollision & 无阴影）
			if (DistStyle.Foliage_StreetTree_Round || DistStyle.Foliage_PalmTree_WestCoast)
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
						const FVector TreePos = CenterPos + SideDir * (CurbPropOffsetCm + 18.0f);
						if (!IsPropPointClearOfSightlines(TreePos, 180.0f, SightlineZones))
						{
							continue;
						}
						bool bTooCloseToLamp = false;
						for (const FVector& ExistingPos : PlacedLampsAndTrees)
						{
							if (FVector::Dist2D(TreePos, ExistingPos) < 350.0f)
							{
								bTooCloseToLamp = true;
								break;
							}
						}
						if (bTooCloseToLamp)
						{
							continue;
						}

						const FIntPoint TreeKey = QuantizeLotWorldXY(TreePos);
						const int32 TreeSeed = ComputeDeterministicLotSeed(Config.DistrictSeed, TreeKey, SideSign);
						FRandomStream TreeRng(TreeSeed);
						UStaticMesh* TreeMesh = (TreeRng.FRand() < 0.35f && DistStyle.Foliage_PalmTree_WestCoast)
							? DistStyle.Foliage_PalmTree_WestCoast.Get()
							: DistStyle.Foliage_StreetTree_Round.Get();
						if (!TreeMesh)
						{
							TreeMesh = DistStyle.Foliage_PalmTree_WestCoast.Get();
						}

						const FQuat TreeRot = FRotator(0.0f, TreeRng.FRandRange(0.0f, 360.0f), 0.0f).Quaternion();
						const float ScaleZ = TreeRng.FRandRange(0.9f, 1.12f);
						AddDistrictMeshInstance(Owner, RootComp, TreeMesh,
							FTransform(TreeRot, TreePos, FVector(1.0f, 1.0f, ScaleZ)), false, false, InOutSet, InOutAllGeneratedComponents);
						PlacedLampsAndTrees.Add(TreePos);
						++OutStats.StreetTreeCount;
					}
				}
			}

			// 2c. 公交站亭联动（开启公交专用道或长直道路中段自动放置）
			const FRoadSegmentSpecialMasks* Masks = SpecialMasksBySplineSnap.Find(Seg.SnapshotIndex);
			const bool bHasBusLane = (Masks && Masks->BusLaneBits != 0);
			if (DistStyle.Prop_BusShelter && (bHasBusLane || Seg.TotalLengthM >= 36.0f))
			{
				const float MidArcM = Seg.TotalLengthM * 0.5f;
				FVector MidPos, MidFwd, MidRight, MidUp;
				if (FRoadGraphTopologyExtractor::SampleSplineAtArcLengthM(Seg.Samples, MidArcM, MidPos, MidFwd, MidRight, MidUp))
				{
					const FVector ShelterPos = MidPos + MidRight * (CurbPropOffsetCm + 45.0f);
					if (IsPropPointClearOfSightlines(ShelterPos, 250.0f, SightlineZones))
					{
						const FQuat ShelterRot = FRotationMatrix::MakeFromYZ(-MidRight, MidUp).ToQuat();
						AddDistrictMeshInstance(Owner, RootComp, DistStyle.Prop_BusShelter.Get(),
							FTransform(ShelterRot, ShelterPos, FVector::OneVector), true, true, InOutSet, InOutAllGeneratedComponents);
						++OutStats.BusShelterCount;
					}
				}
			}
		}
	}
}
