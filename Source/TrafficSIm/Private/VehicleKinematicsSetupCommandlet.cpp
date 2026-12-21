#include "VehicleKinematicsSetupCommandlet.h"

DEFINE_LOG_CATEGORY_STATIC(LogVehicleKinematicsSetup, Log, All);

#if WITH_EDITOR

#include "AssetRegistry/AssetRegistryModule.h"
#include "Engine/SkeletalMesh.h"
#include "Engine/StaticMesh.h"
#include "HAL/FileManager.h"
#include "IntersectionConflictSolver.h"
#include "MassCrowdFragments.h"
#include "MassEntityConfigAsset.h"
#include "MassLODTypes.h"
#include "MassMovableVisualizationTrait.h"
#include "MassRepresentationTypes.h"
#include "MassVisualizationTrait.h"
#include "Materials/Material.h"
#include "Materials/MaterialExpressionAdd.h"
#include "Materials/MaterialExpressionConstant.h"
#include "Materials/MaterialExpressionMaterialFunctionCall.h"
#include "Materials/MaterialFunction.h"
#include "Materials/MaterialInstance.h"
#include "Materials/MaterialInstanceConstant.h"
#include "MaterialShared.h"
#include "MeshDescription.h"
#include "Misc/PackageName.h"
#include "Misc/Paths.h"
#include "PhysicsEngine/BodySetup.h"
#include "ReferenceSkeleton.h"
#include "StaticMeshAttributes.h"
#include "TrafficCrashVehicleTypes.h"
#include "TrafficSimulationConfig.h"
#include "UObject/Package.h"
#include "UObject/SavePackage.h"
#include "VehicleKinematicsTrait.h"
#include "Components/InstancedStaticMeshComponent.h"

namespace
{
	constexpr const TCHAR* CNVehicleKitMeshPath = TEXT("/Game/Blender2UE/CNVehicleKit/Meshes");
	constexpr const TCHAR* SeparatedMeshAssetDir = TEXT("/Game/Blender2UE/CNVehicleKit/Separated");
	constexpr const TCHAR* SharedWheelAssetPath = TEXT("/Game/Blender2UE/CNVehicleKit/Separated/SM_CNVeh_Wheel.SM_CNVeh_Wheel");
	constexpr const TCHAR* VehicleDataAssetDir = TEXT("/Game/TrafficSim/Vehicles");
	constexpr const TCHAR* LegacyEntityParentPath = TEXT("/TrafficSIm/MassTraffic/DataAsset/DA_EntityConfig.DA_EntityConfig");
	constexpr const TCHAR* LegacyTemplateCarPath = TEXT("/TrafficSIm/MassTraffic/DataAsset/VehicleTypes/DA_MassTraffic_Type1_Compact.DA_MassTraffic_Type1_Compact");
	constexpr const TCHAR* DefaultTrafficConfigPath = TEXT("/Game/Map/TrafficJam/Zoo/DA_TrafficConfig.DA_TrafficConfig");

	struct FCNVehiclePresetSpec
	{
		const TCHAR* MeshName;
		const TCHAR* DataAssetName;
		float SpawnProportion;
		float MaxSteerDeg;
		bool bInDefaultTrafficConfig;
	};

	static const FCNVehiclePresetSpec GCNVehiclePresets[] = {
		{ TEXT("SM_CNVeh_Sedan"),         TEXT("DA_MassTraffic_CNVeh_Sedan"),         1.5f, 35.0f, true  },
		{ TEXT("SM_CNVeh_EV_Sedan"),      TEXT("DA_MassTraffic_CNVeh_EV_Sedan"),      1.5f, 35.0f, true  },
		{ TEXT("SM_CNVeh_EV_Mini"),       TEXT("DA_MassTraffic_CNVeh_EV_Mini"),       1.0f, 36.0f, true  },
		{ TEXT("SM_CNVeh_SUV"),           TEXT("DA_MassTraffic_CNVeh_SUV"),           1.4f, 34.0f, true  },
		{ TEXT("SM_CNVeh_Taxi"),          TEXT("DA_MassTraffic_CNVeh_Taxi"),          1.2f, 35.0f, true  },
		{ TEXT("SM_CNVeh_MPV"),           TEXT("DA_MassTraffic_CNVeh_MPV"),           0.8f, 33.0f, true  },
		{ TEXT("SM_CNVeh_LightBoxTruck"), TEXT("DA_MassTraffic_CNVeh_LightBoxTruck"), 0.5f, 30.0f, true  },
		{ TEXT("SM_CNVeh_EV_CityBus"),    TEXT("DA_MassTraffic_CNVeh_EV_CityBus"),    0.4f, 28.0f, true  },
		{ TEXT("SM_CNVeh_Minivan"),       TEXT("DA_MassTraffic_CNVeh_Minivan"),       0.8f, 34.0f, false },
		{ TEXT("SM_CNVeh_CargoVan"),      TEXT("DA_MassTraffic_CNVeh_CargoVan"),      0.6f, 33.0f, false },
		{ TEXT("SM_CNVeh_CN_PoliceCar"),  TEXT("DA_MassTraffic_CNVeh_CN_PoliceCar"),  0.3f, 35.0f, false },
		{ TEXT("SM_CNVeh_CN_Ambulance"),  TEXT("DA_MassTraffic_CNVeh_CN_Ambulance"),  0.3f, 32.0f, false },
		{ TEXT("SM_CNVeh_CN_FireTruck"),  TEXT("DA_MassTraffic_CNVeh_CN_FireTruck"),  0.2f, 28.0f, false },
		{ TEXT("SM_CNVeh_CN_SchoolBus"),  TEXT("DA_MassTraffic_CNVeh_CN_SchoolBus"),  0.2f, 28.0f, false },
	};

	bool IsWheelTireOrRimSlot(const FName SlotName)
	{
		const FString Lower = SlotName.ToString().ToLower();
		return Lower.Contains(TEXT("wheelrubber"))
			|| Lower.Contains(TEXT("wheelrim"))
			|| Lower.Contains(TEXT("wheel"))
			|| Lower.Contains(TEXT("tire"))
			|| Lower.Contains(TEXT("tyre"));
	}

	bool IsWheelRimSlot(const FName SlotName)
	{
		const FString Lower = SlotName.ToString().ToLower();
		return Lower.Contains(TEXT("wheelrim")) || Lower.Contains(TEXT("rim"));
	}

	bool IsBrakeDiscBackingSlot(const FName SlotName)
	{
		const FString Lower = SlotName.ToString().ToLower();
		return Lower.Contains(TEXT("trimdark"))
			|| Lower.Contains(TEXT("caliper"))
			|| Lower.Contains(TEXT("disc"));
	}

	struct FCitySampleVehicleSpec
	{
		const TCHAR* FolderName;       // vehCar_vehicle02
		const TCHAR* DataAssetName;    // DA_MassTraffic_CS_vehCar_vehicle02
		float SpawnProportion;
		float MaxSteerDeg;
		float MassKg;
		bool bPreferSplitVanNoWheel;
	};

	static const FCitySampleVehicleSpec GCitySamplePresets[] = {
		{ TEXT("vehCar_vehicle02"),   TEXT("DA_MassTraffic_CS_vehCar_vehicle02"),   1.5f, 35.0f, 1550.0f, false },
		{ TEXT("vehCar_vehicle03"),   TEXT("DA_MassTraffic_CS_vehCar_vehicle03"),   1.5f, 35.0f, 1600.0f, false },
		{ TEXT("vehCar_vehicle05"),   TEXT("DA_MassTraffic_CS_vehCar_vehicle05"),   1.5f, 35.0f, 1650.0f, false },
		{ TEXT("vehVan_vehicle01"),   TEXT("DA_MassTraffic_CS_vehVan_vehicle01"),   1.0f, 33.0f, 2400.0f, true  },
		{ TEXT("vehTruck_vehicle04"), TEXT("DA_MassTraffic_CS_vehTruck_vehicle04"), 0.7f, 30.0f, 4500.0f, false },
		{ TEXT("vehBus_vehicle10"),   TEXT("DA_MassTraffic_CS_vehBus_vehicle10"),   0.5f, 28.0f, 9200.0f, false },
	};

	FBox ComputeMeshDescriptionBounds(const FMeshDescription& MeshDesc)
	{
		FStaticMeshAttributes Attrs(const_cast<FMeshDescription&>(MeshDesc));
		TVertexAttributesConstRef<FVector3f> Positions = Attrs.GetVertexPositions();
		FBox Box(ForceInit);
		for (const FVertexID VertID : MeshDesc.Vertices().GetElementIDs())
		{
			Box += FVector(Positions[VertID]);
		}
		return Box;
	}

	bool SaveAssetPackage(UObject* Asset, FString& OutError)
	{
		if (!Asset)
		{
			OutError = TEXT("SaveAssetPackage: Asset 为空");
			return false;
		}
		UPackage* Pkg = Asset->GetOutermost();
		if (!Pkg)
		{
			OutError = FString::Printf(TEXT("SaveAssetPackage: 无法定位 Package (%s)"), *Asset->GetName());
			return false;
		}

		FString Filename;
		if (!FPackageName::TryConvertLongPackageNameToFilename(Pkg->GetName(), Filename, FPackageName::GetAssetPackageExtension()))
		{
			OutError = FString::Printf(TEXT("无法转换包名至路径: %s"), *Pkg->GetName());
			return false;
		}

		IFileManager::Get().MakeDirectory(*FPaths::GetPath(Filename), true);

		FSavePackageArgs SaveArgs;
		SaveArgs.TopLevelFlags = RF_Public | RF_Standalone;
		SaveArgs.SaveFlags = SAVE_NoError;
		SaveArgs.bWarnOfLongFilename = false;
		SaveArgs.bSlowTask = false;

		if (!UPackage::SavePackage(Pkg, Asset, *Filename, SaveArgs))
		{
			OutError = FString::Printf(TEXT("SavePackage 失败: %s -> %s"), *Pkg->GetName(), *Filename);
			return false;
		}
		return true;
	}

	UMaterialInterface* ResolveOriginalSourceMaterial(UMaterialInterface* Mat)
	{
		if (!Mat)
		{
			return nullptr;
		}
		if (UMaterialInstance* MI = Cast<UMaterialInstance>(Mat))
		{
			const FString Name = MI->GetName();
			if ((Name.EndsWith(TEXT("_WPO_On")) || Name.Contains(TEXT("_WPO_On_")) || Name.EndsWith(TEXT("_WPO_Off")))
				&& MI->Parent)
			{
				return MI->Parent;
			}
		}
		return Mat;
	}

	/** 清除单个母材质中的 MF_VehicleKinematicsWPO 注入节点与连线 */
	bool CleanupKinematicsWPOFromMaterial(UMaterial* BaseMat, bool& OutModified, FString& OutError)
	{
		OutModified = false;
		if (!BaseMat)
		{
			return true;
		}

		UMaterialEditorOnlyData* EditorData = BaseMat->GetEditorOnlyData();
		if (!EditorData)
		{
			return true;
		}

		TArray<UMaterialExpressionMaterialFunctionCall*> CallsToRemove;
		for (UMaterialExpression* Expr : EditorData->ExpressionCollection.Expressions)
		{
			if (UMaterialExpressionMaterialFunctionCall* Call = Cast<UMaterialExpressionMaterialFunctionCall>(Expr))
			{
				const bool bIsKinFunc = (Call->Desc == TEXT("TrafficSim_VehicleKinematicsWPO"))
					|| (Call->MaterialFunction && Call->MaterialFunction->GetPathName().Contains(TEXT("MF_VehicleKinematicsWPO")));
				if (bIsKinFunc)
				{
					CallsToRemove.Add(Call);
				}
			}
		}

		if (CallsToRemove.IsEmpty() && BaseMat->bUsedWithInstancedStaticMeshes)
		{
			return true;
		}

		if (!CallsToRemove.IsEmpty())
		{
			for (UMaterialExpressionMaterialFunctionCall* Call : CallsToRemove)
			{
				if (EditorData->WorldPositionOffset.Expression == Call)
				{
					EditorData->WorldPositionOffset.Expression = nullptr;
					EditorData->WorldPositionOffset.OutputIndex = 0;
				}
				else if (UMaterialExpressionAdd* AddExpr = Cast<UMaterialExpressionAdd>(EditorData->WorldPositionOffset.Expression))
				{
					if (AddExpr->A.Expression == Call)
					{
						EditorData->WorldPositionOffset.Expression = AddExpr->B.Expression;
						EditorData->WorldPositionOffset.OutputIndex = AddExpr->B.OutputIndex;
						EditorData->ExpressionCollection.RemoveExpression(AddExpr);
					}
					else if (AddExpr->B.Expression == Call)
					{
						EditorData->WorldPositionOffset.Expression = AddExpr->A.Expression;
						EditorData->WorldPositionOffset.OutputIndex = AddExpr->A.OutputIndex;
						EditorData->ExpressionCollection.RemoveExpression(AddExpr);
					}
				}
				EditorData->ExpressionCollection.RemoveExpression(Call);
			}
			OutModified = true;
		}

		if (!BaseMat->bUsedWithInstancedStaticMeshes)
		{
			BaseMat->bUsedWithInstancedStaticMeshes = true;
			OutModified = true;
		}

		if (OutModified)
		{
			BaseMat->PreEditChange(nullptr);
			BaseMat->PostEditChange();
			BaseMat->UpdateCachedExpressionData();

			if (FMaterialResource* MatRes = BaseMat->GetMaterialResource(GMaxRHIFeatureLevel))
			{
				MatRes->FinishCompilation();
				const TArray<FString>& Errors = MatRes->GetCompileErrors();
				if (!Errors.IsEmpty())
				{
					OutError = FString::Printf(TEXT("清理 WPO 后材质 %s 编译失败: %s"),
						*BaseMat->GetPathName(), *FString::Join(Errors, TEXT(" | ")));
					return false;
				}
			}

			BaseMat->MarkPackageDirty();
			if (!SaveAssetPackage(BaseMat, OutError))
			{
				return false;
			}
		}
		return true;
	}

	/** 还原原版 CNVehicleKit 整车：切回原母材质、移除 _WPO_Off 多余槽位、裁回单个 LOD0 */
	bool RestoreOriginalVehicleStaticMesh(UStaticMesh* Mesh, bool& OutModified, FString& OutError)
	{
		OutModified = false;
		if (!Mesh)
		{
			return true;
		}

		TArray<FStaticMaterial>& StaticMats = Mesh->GetStaticMaterials();
		TArray<int32> KeepSlotMap;
		TArray<FStaticMaterial> CleanMats;
		KeepSlotMap.Init(INDEX_NONE, StaticMats.Num());

		for (int32 i = 0; i < StaticMats.Num(); ++i)
		{
			const FString SlotStr = StaticMats[i].MaterialSlotName.ToString();
			const bool bIsWpoOffSlot = SlotStr.EndsWith(TEXT("_WPO_Off"));
			UMaterialInterface* OrigMat = ResolveOriginalSourceMaterial(StaticMats[i].MaterialInterface);
			if (OrigMat != StaticMats[i].MaterialInterface)
			{
				OutModified = true;
			}

			if (bIsWpoOffSlot)
			{
				OutModified = true;
				continue;
			}

			FStaticMaterial NewMat = StaticMats[i];
			NewMat.MaterialInterface = OrigMat;
			KeepSlotMap[i] = CleanMats.Add(NewMat);
		}

		if (Mesh->GetNumSourceModels() > 1)
		{
			Mesh->SetNumSourceModels(1);
			OutModified = true;
		}

		if (OutModified)
		{
			StaticMats = MoveTemp(CleanMats);
			FMeshSectionInfoMap& SecMap = Mesh->GetSectionInfoMap();
			const int32 NumLod0Sections = Mesh->GetNumSections(0);
			for (int32 SecIdx = 0; SecIdx < NumLod0Sections; ++SecIdx)
			{
				if (SecMap.IsValidSection(0, SecIdx))
				{
					FMeshSectionInfo Info = SecMap.Get(0, SecIdx);
					if (KeepSlotMap.IsValidIndex(Info.MaterialIndex) && KeepSlotMap[Info.MaterialIndex] != INDEX_NONE)
					{
						Info.MaterialIndex = KeepSlotMap[Info.MaterialIndex];
						SecMap.Set(0, SecIdx, Info);
					}
				}
			}

			Mesh->bAutoComputeLODScreenSize = true;
			Mesh->Build(false);
			Mesh->MarkPackageDirty();
			if (!SaveAssetPackage(Mesh, OutError))
			{
				return false;
			}
		}
		return true;
	}

	/** 由筛选后的 FMeshDescription 创建并保存独立 UStaticMesh（仅保留实际用到的材质槽） */
	UStaticMesh* BuildSeparatedStaticMeshAsset(
		const FString& TargetObjectPath,
		const FMeshDescription& FilteredMeshDesc,
		const UStaticMesh* SourceStaticMesh,
		const bool bDisableCollision,
		FString& OutError)
	{
		const FString LongPkgName = FPackageName::ObjectPathToPackageName(TargetObjectPath);
		const FString AssetName = FPackageName::ObjectPathToObjectName(TargetObjectPath);

		UPackage* Pkg = CreatePackage(*LongPkgName);
		if (!Pkg)
		{
			OutError = FString::Printf(TEXT("无法创建 StaticMesh Package: %s"), *LongPkgName);
			return nullptr;
		}
		Pkg->FullyLoad();

		UStaticMesh* NewMesh = FindObject<UStaticMesh>(Pkg, *AssetName);
		if (!NewMesh && FPackageName::DoesPackageExist(LongPkgName))
		{
			NewMesh = LoadObject<UStaticMesh>(nullptr, *TargetObjectPath);
		}
		if (!NewMesh)
		{
			NewMesh = NewObject<UStaticMesh>(Pkg, *AssetName, RF_Public | RF_Standalone);
		}
		if (!NewMesh)
		{
			OutError = FString::Printf(TEXT("无法创建 StaticMesh 对象: %s"), *TargetObjectPath);
			return nullptr;
		}

		// 根据 FilteredMeshDesc 中保留的 PolygonGroups 精确收集材质映射
		FStaticMeshAttributes Attrs(const_cast<FMeshDescription&>(FilteredMeshDesc));
		TPolygonGroupAttributesConstRef<FName> SlotNames = Attrs.GetPolygonGroupMaterialSlotNames();

		TMap<FName, UMaterialInterface*> SrcSlotToMat;
		if (SourceStaticMesh)
		{
			for (const FStaticMaterial& SrcMat : SourceStaticMesh->GetStaticMaterials())
			{
				UMaterialInterface* CleanMat = ResolveOriginalSourceMaterial(SrcMat.MaterialInterface);
				SrcSlotToMat.FindOrAdd(SrcMat.ImportedMaterialSlotName) = CleanMat;
				SrcSlotToMat.FindOrAdd(SrcMat.MaterialSlotName) = CleanMat;
			}
		}

		TArray<FStaticMaterial> NewStaticMaterials;
		for (const FPolygonGroupID PGID : FilteredMeshDesc.PolygonGroups().GetElementIDs())
		{
			const FName SlotName = SlotNames[PGID];
			UMaterialInterface* const* FoundMat = SrcSlotToMat.Find(SlotName);
			UMaterialInterface* AssignedMat = FoundMat ? *FoundMat : nullptr;
			NewStaticMaterials.Emplace(AssignedMat, SlotName, SlotName);
		}

		NewMesh->SetNumSourceModels(1);
		NewMesh->GetStaticMaterials() = MoveTemp(NewStaticMaterials);
		FStaticMeshSourceModel& SrcModel0 = NewMesh->GetSourceModel(0);
		SrcModel0.BuildSettings.bGenerateLightmapUVs = false;
		SrcModel0.BuildSettings.bRecomputeNormals = false;
		SrcModel0.BuildSettings.bRecomputeTangents = false;
		SrcModel0.ScreenSize.Default = 1.0f;

		NewMesh->GetSectionInfoMap().Clear();
		UStaticMesh::FBuildMeshDescriptionsParams BuildParams;
		BuildParams.bCommitMeshDescription = true;
		BuildParams.bFastBuild = false;
		if (!NewMesh->BuildFromMeshDescriptions({ &FilteredMeshDesc }, BuildParams))
		{
			OutError = FString::Printf(TEXT("BuildFromMeshDescriptions 失败: %s"), *TargetObjectPath);
			return nullptr;
		}

		// 重置 SectionInfoMap 使每个材质槽对应正确的 MaterialIndex
		FMeshSectionInfoMap& SecMap = NewMesh->GetSectionInfoMap();
		const int32 NumSec = NewMesh->GetNumSections(0);
		for (int32 SecIdx = 0; SecIdx < NumSec; ++SecIdx)
		{
			FMeshSectionInfo Info = SecMap.Get(0, SecIdx);
			if (NewMesh->GetStaticMaterials().IsValidIndex(SecIdx))
			{
				Info.MaterialIndex = SecIdx;
				SecMap.Set(0, SecIdx, Info);
			}
		}

		if (bDisableCollision)
		{
			if (UBodySetup* BodySetup = NewMesh->GetBodySetup())
			{
				BodySetup->CollisionTraceFlag = ECollisionTraceFlag::CTF_UseSimpleAsComplex;
				BodySetup->AggGeom.EmptyElements();
			}
		}

		NewMesh->CalculateExtendedBounds();
		NewMesh->MarkPackageDirty();
		FAssetRegistryModule::AssetCreated(NewMesh);

		if (!SaveAssetPackage(NewMesh, OutError))
		{
			return nullptr;
		}
		return NewMesh;
	}

	/** 规范化任意独立车轮静态网格：几何轴心归零 (0,0,0) 且外毂朝向 +Y */
	bool PrepareCenteredCitySampleWheel(
		UStaticMesh* SrcWheelMesh,
		const FString& TargetObjectPath,
		UStaticMesh*& OutCenteredWheelMesh,
		float& OutRadiusCm,
		float& OutWidthCm,
		FString& OutError)
	{
		if (!SrcWheelMesh || !SrcWheelMesh->GetMeshDescription(0))
		{
			OutError = TEXT("源车轮静态网格缺少 LOD0 MeshDescription");
			return false;
		}

		FMeshDescription WheelDesc = *SrcWheelMesh->GetMeshDescription(0);
		FStaticMeshAttributes Attrs(WheelDesc);
		TVertexAttributesRef<FVector3f> Positions = Attrs.GetVertexPositions();
		TPolygonGroupAttributesConstRef<FName> SlotNames = Attrs.GetPolygonGroupMaterialSlotNames();

		const FBox OrigBox = ComputeMeshDescriptionBounds(WheelDesc);
		if (!OrigBox.IsValid)
		{
			OutError = FString::Printf(TEXT("%s 包围盒无效"), *SrcWheelMesh->GetName());
			return false;
		}

		const FVector3f OffsetToZero(OrigBox.GetCenter());
		for (const FVertexID VertID : WheelDesc.Vertices().GetElementIDs())
		{
			Positions[VertID] -= OffsetToZero;
		}

		double RimYSum = 0.0;
		int32 RimVertCount = 0;
		for (const FPolygonID PolyID : WheelDesc.Polygons().GetElementIDs())
		{
			const FName SlotName = SlotNames[WheelDesc.GetPolygonPolygonGroup(PolyID)];
			if (IsWheelRimSlot(SlotName))
			{
				TArray<FVertexInstanceID> Insts;
				WheelDesc.GetPolygonVertexInstances(PolyID, Insts);
				for (const FVertexInstanceID InstID : Insts)
				{
					RimYSum += Positions[WheelDesc.GetVertexInstanceVertex(InstID)].Y;
					++RimVertCount;
				}
			}
		}
		if (RimVertCount > 0 && (RimYSum / static_cast<double>(RimVertCount)) < 0.0)
		{
			TVertexInstanceAttributesRef<FVector3f> Normals = Attrs.GetVertexInstanceNormals();
			TVertexInstanceAttributesRef<FVector3f> Tangents = Attrs.GetVertexInstanceTangents();
			for (const FVertexID VertID : WheelDesc.Vertices().GetElementIDs())
			{
				Positions[VertID].X = -Positions[VertID].X;
				Positions[VertID].Y = -Positions[VertID].Y;
			}
			for (const FVertexInstanceID InstID : WheelDesc.VertexInstances().GetElementIDs())
			{
				Normals[InstID].X = -Normals[InstID].X;
				Normals[InstID].Y = -Normals[InstID].Y;
				Tangents[InstID].X = -Tangents[InstID].X;
				Tangents[InstID].Y = -Tangents[InstID].Y;
			}
		}

		const FBox CenteredBox = ComputeMeshDescriptionBounds(WheelDesc);
		const FVector Size = CenteredBox.GetSize();
		if (Size.Y >= Size.X || Size.Y >= Size.Z)
		{
			OutError = FString::Printf(TEXT("车轮网格 [%s] 尺寸轴向异常 Size=(%.1f, %.1f, %.1f) cm"),
				*SrcWheelMesh->GetName(), Size.X, Size.Y, Size.Z);
			return false;
		}
		OutRadiusCm = static_cast<float>(0.25 * (Size.X + Size.Z));
		OutWidthCm = static_cast<float>(Size.Y);

		OutCenteredWheelMesh = BuildSeparatedStaticMeshAsset(TargetObjectPath, WheelDesc, SrcWheelMesh, /*bDisableCollision=*/true, OutError);
		return OutCenteredWheelMesh != nullptr;
	}

	/** 从完整整车与无轮车身的多边形面心差集，或骨骼引用测定精确 4 轮坐标 */
	bool MeasureCitySampleWheelMounts(
		const UStaticMesh* CombinedMesh,
		const UStaticMesh* NoWheelMesh,
		const USkeletalMesh* SkeletalMesh,
		const float MeasuredWheelRadiusCm,
		const float MeasuredWheelWidthCm,
		TArray<FVehicleWheelMount>& OutMounts,
		FString& OutStrategy,
		FString& OutError)
	{
		OutMounts.Reset();

		auto FinalizeSymmetricMounts = [MeasuredWheelRadiusCm, MeasuredWheelWidthCm, &OutMounts](const FVector (&RawCenters)[4])
		{
			const float FrontX = static_cast<float>(0.5 * (RawCenters[0].X + RawCenters[1].X));
			const float RearX = static_cast<float>(0.5 * (RawCenters[2].X + RawCenters[3].X));
			const float TrackHalfY = static_cast<float>(0.25 * (
				FMath::Abs(RawCenters[0].Y) + FMath::Abs(RawCenters[1].Y) +
				FMath::Abs(RawCenters[2].Y) + FMath::Abs(RawCenters[3].Y)));
			const float CenterZ = static_cast<float>(0.25 * (
				RawCenters[0].Z + RawCenters[1].Z + RawCenters[2].Z + RawCenters[3].Z));

			const FVector Sym[4] = {
				FVector(FrontX, -TrackHalfY, CenterZ),
				FVector(FrontX,  TrackHalfY, CenterZ),
				FVector(RearX,  -TrackHalfY, CenterZ),
				FVector(RearX,   TrackHalfY, CenterZ)
			};
			for (int32 q = 0; q < 4; ++q)
			{
				FVehicleWheelMount M;
				M.LocalOffset = Sym[q];
				M.RadiusCm = MeasuredWheelRadiusCm;
				M.WidthCm = MeasuredWheelWidthCm;
				M.bSteerable = (q < 2);
				M.bRightSide = (q % 2 == 1);
				OutMounts.Add(M);
			}
		};

		// 策略 1：优先从 SkeletalMesh 参考骨架读取轮骨 ComponentSpace 坐标（wheel_fl/fr/rl/rr 或 wheel_front_l 等）
		if (SkeletalMesh)
		{
			const FReferenceSkeleton& RefSkel = SkeletalMesh->GetRefSkeleton();
			const TArray<FTransform>& LocalRefPoses = RefSkel.GetRefBonePose();
			TArray<FTransform> CompPoses;
			CompPoses.SetNum(RefSkel.GetNum());

			TArray<FVector> WheelBonePositions;
			for (int32 i = 0; i < RefSkel.GetNum(); ++i)
			{
				const int32 ParentIdx = RefSkel.GetParentIndex(i);
				CompPoses[i] = (ParentIdx >= 0 && CompPoses.IsValidIndex(ParentIdx))
					? (LocalRefPoses[i] * CompPoses[ParentIdx])
					: LocalRefPoses[i];

				const FString BoneLower = RefSkel.GetBoneName(i).ToString().ToLower();
				const bool bIsWheelBone = BoneLower.Contains(TEXT("wheel"))
					&& !BoneLower.Contains(TEXT("steering"))
					&& !BoneLower.Contains(TEXT("well"))
					&& !BoneLower.Contains(TEXT("arch"));
				if (bIsWheelBone)
				{
					const FVector Pos = CompPoses[i].GetLocation();
					if (FMath::Abs(Pos.Y) > 45.0 && Pos.Z >= 10.0 && Pos.Z <= 95.0)
					{
						WheelBonePositions.Add(Pos);
					}
				}
			}

			if (WheelBonePositions.Num() >= 4)
			{
				FBox TotalBox(ForceInit);
				for (const FVector& P : WheelBonePositions)
				{
					TotalBox += P;
				}
				const FVector Mid = TotalBox.GetCenter();
				FBox Quads[4] = { FBox(ForceInit), FBox(ForceInit), FBox(ForceInit), FBox(ForceInit) };
				for (const FVector& P : WheelBonePositions)
				{
					const int32 QIdx = (P.X >= Mid.X ? 0 : 2) + (P.Y >= Mid.Y ? 1 : 0);
					Quads[QIdx] += P;
				}
				if (Quads[0].IsValid && Quads[1].IsValid && Quads[2].IsValid && Quads[3].IsValid)
				{
					const FVector Raw[4] = { Quads[0].GetCenter(), Quads[1].GetCenter(), Quads[2].GetCenter(), Quads[3].GetCenter() };
					FinalizeSymmetricMounts(Raw);
					OutStrategy = TEXT("SkeletalMeshWheelBones");
					return true;
				}
			}
		}

		// 策略 2：通过完整整车与无轮车身的多边形位置差集直接定位 4 轮
		if (CombinedMesh && CombinedMesh->GetMeshDescription(0) && NoWheelMesh && NoWheelMesh->GetMeshDescription(0))
		{
			const FMeshDescription& FullDesc = *CombinedMesh->GetMeshDescription(0);
			const FMeshDescription& BodyDesc = *NoWheelMesh->GetMeshDescription(0);

			FStaticMeshAttributes FullAttrs(const_cast<FMeshDescription&>(FullDesc));
			FStaticMeshAttributes BodyAttrs(const_cast<FMeshDescription&>(BodyDesc));
			TVertexAttributesConstRef<FVector3f> FullPos = FullAttrs.GetVertexPositions();
			TVertexAttributesConstRef<FVector3f> BodyPos = BodyAttrs.GetVertexPositions();

			TSet<FIntVector> BodyFaceCells;
			BodyFaceCells.Reserve(BodyDesc.Polygons().Num());
			for (const FPolygonID PolyID : BodyDesc.Polygons().GetElementIDs())
			{
				TArray<FVertexInstanceID> Insts;
				BodyDesc.GetPolygonVertexInstances(PolyID, Insts);
				FVector Sum = FVector::ZeroVector;
				for (const FVertexInstanceID InstID : Insts)
				{
					Sum += FVector(BodyPos[BodyDesc.GetVertexInstanceVertex(InstID)]);
				}
				if (!Insts.IsEmpty())
				{
					const FVector C = Sum / static_cast<double>(Insts.Num());
					BodyFaceCells.Add(FIntVector(FMath::RoundToInt(C.X), FMath::RoundToInt(C.Y), FMath::RoundToInt(C.Z)));
				}
			}

			TArray<FBox> WheelPolyBoxes;
			FBox AllWheelBox(ForceInit);
			for (const FPolygonID PolyID : FullDesc.Polygons().GetElementIDs())
			{
				TArray<FVertexInstanceID> Insts;
				FullDesc.GetPolygonVertexInstances(PolyID, Insts);
				FBox PolyBox(ForceInit);
				FVector Sum = FVector::ZeroVector;
				for (const FVertexInstanceID InstID : Insts)
				{
					const FVector P(FullPos[FullDesc.GetVertexInstanceVertex(InstID)]);
					PolyBox += P;
					Sum += P;
				}
				if (!Insts.IsEmpty())
				{
					const FVector C = Sum / static_cast<double>(Insts.Num());
					const FIntVector Cell(FMath::RoundToInt(C.X), FMath::RoundToInt(C.Y), FMath::RoundToInt(C.Z));
					if (!BodyFaceCells.Contains(Cell) && PolyBox.Max.Z < MeasuredWheelRadiusCm * 2.3f)
					{
						WheelPolyBoxes.Add(PolyBox);
						AllWheelBox += PolyBox;
					}
				}
			}

			if (AllWheelBox.IsValid && WheelPolyBoxes.Num() >= 4)
			{
				const FVector Mid = AllWheelBox.GetCenter();
				FBox Quads[4] = { FBox(ForceInit), FBox(ForceInit), FBox(ForceInit), FBox(ForceInit) };
				for (const FBox& B : WheelPolyBoxes)
				{
					const FVector C = B.GetCenter();
					const int32 QIdx = (C.X >= Mid.X ? 0 : 2) + (C.Y >= Mid.Y ? 1 : 0);
					Quads[QIdx] += B;
				}
				if (Quads[0].IsValid && Quads[1].IsValid && Quads[2].IsValid && Quads[3].IsValid)
				{
					const FVector Raw[4] = { Quads[0].GetCenter(), Quads[1].GetCenter(), Quads[2].GetCenter(), Quads[3].GetCenter() };
					FinalizeSymmetricMounts(Raw);
					OutStrategy = TEXT("MeshDiffNoWheel");
					return true;
				}
			}
		}

		OutError = TEXT("策略 1（轮骨）与策略 2（整车与无轮车身差集）均未能定位 4 轮坐标");
		return false;
	}

	/** 自动扫描并组装 CitySample 车型的碰撞物理破坏档案（骨骼/车身盒体/脱落车门与车灯/车轮） */
	FVehicleCrashProfile BuildCitySampleCrashProfile(
		const FString& FolderName,
		USkeletalMesh* DestructibleMesh,
		UStaticMesh* CombinedMesh,
		const TArray<FVehicleWheelMount>& WheelMounts,
		const float MassKg)
	{
		FVehicleCrashProfile Profile;
		Profile.DestructibleMesh = DestructibleMesh;
		Profile.FallbackStaticMesh = CombinedMesh;
		Profile.MassKg = MassKg;

		const FBox Bounds = CombinedMesh ? CombinedMesh->GetBoundingBox() : FBox(FVector(-220, -95, 0), FVector(220, 95, 148));
		const FVector Size = Bounds.GetSize();
		const FVector Center = Bounds.GetCenter();

		Profile.ChassisBoxExtent = FVector(Size.X * 0.48, Size.Y * 0.47, FMath::Clamp(Size.Z * 0.28, 36.0, 72.0));
		// 底盘刚体底面贴近轮胎接地面（+1.0 cm 防初始穿地），避免物理落地后轮胎下沉陷进路面
		Profile.ChassisBoxCenterOffset = FVector(Center.X, Center.Y, Bounds.Min.Z + Profile.ChassisBoxExtent.Z + 1.0);
		Profile.CabinBoxExtent = FVector(Size.X * 0.28, Size.Y * 0.42, FMath::Clamp(Size.Z * 0.24, 28.0, 62.0));
		Profile.CabinBoxCenterOffset = FVector(Center.X - Size.X * 0.05, Center.Y, FMath::Max(Profile.ChassisBoxCenterOffset.Z + Profile.ChassisBoxExtent.Z + 12.0, Bounds.Max.Z - Profile.CabinBoxExtent.Z));
		Profile.HoodSmokeLocalOffset = FVector(Bounds.Max.X - Size.X * 0.18, 0.0, Bounds.Min.Z + Size.Z * 0.56);

		// 检查 DestructibleMesh 自身是否包含车轮骨骼（若无则需要附加静态轮防缺失）
		bool bHasWheelBoneInSkel = false;
		auto FindMatchingBone = [DestructibleMesh](const TArray<FString>& Substrings) -> FName
		{
			if (!DestructibleMesh)
			{
				return NAME_None;
			}
			const FReferenceSkeleton& RefSkel = DestructibleMesh->GetRefSkeleton();
			for (int32 i = 0; i < RefSkel.GetNum(); ++i)
			{
				const FName BoneName = RefSkel.GetBoneName(i);
				const FString Lower = BoneName.ToString().ToLower();
				for (const FString& Sub : Substrings)
				{
					if (Lower.Contains(Sub))
					{
						return BoneName;
					}
				}
			}
			return NAME_None;
		};

		if (DestructibleMesh)
		{
			bHasWheelBoneInSkel = !FindMatchingBone({ TEXT("wheel_") }).IsNone();
		}
		Profile.bAttachFallbackWheels = !bHasWheelBoneInSkel;

		const FString MeshBase = FString::Printf(TEXT("/Game/Vehicle/%s/Mesh"), *FolderName);
		auto TryAddPart = [&](const FName PartName, const FString& AssetShortName, const FVector& DefaultOffset, const FName HideBone, const float TriggerRadius, const float MinSpeed)
		{
			const FString PkgPath = FString::Printf(TEXT("%s/%s"), *MeshBase, *AssetShortName);
			if (!FPackageName::DoesPackageExist(PkgPath))
			{
				return;
			}
			const FString ObjPath = FString::Printf(TEXT("%s.%s"), *PkgPath, *AssetShortName);
			if (UStaticMesh* PartMesh = LoadObject<UStaticMesh>(nullptr, *ObjPath))
			{
				FVehicleDetachablePartSpec Spec;
				Spec.PartName = PartName;
				Spec.PartMesh = PartMesh;
				const FBox PartBox = PartMesh->GetBoundingBox();
				// 若零件导出处于世界装配原位（中心显著偏离原点），直接使用实测偏移；否则用预设局部坐标
				Spec.LocalOffset = (PartBox.IsValid && PartBox.GetCenter().Size() > 25.0)
					? PartBox.GetCenter()
					: DefaultOffset;
				Spec.HideBoneName = HideBone;
				Spec.TriggerRadiusCm = TriggerRadius;
				Spec.MinImpulseSpeedCmPerSec = MinSpeed;
				Profile.DetachableParts.Add(Spec);
			}
		};

		const float FrontX = Bounds.Max.X - Size.X * 0.10;
		const float RearX = Bounds.Min.X + Size.X * 0.08;
		const float DoorX = Center.X + Size.X * 0.06;
		const float HalfY = Size.Y * 0.45;
		const float LightZ = Bounds.Min.Z + Size.Z * 0.42;

		TryAddPart(TEXT("DoorFL"),     FString::Printf(TEXT("SM_Door_Front_L_%s"), *FolderName), FVector(DoorX, -HalfY, LightZ), FindMatchingBone({ TEXT("door_front_anim_l"), TEXT("door_front_l") }), 165.0f, 300.0f);
		TryAddPart(TEXT("DoorFR"),     FString::Printf(TEXT("SM_Door_Front_R_%s"), *FolderName), FVector(DoorX,  HalfY, LightZ), FindMatchingBone({ TEXT("door_front_anim_r"), TEXT("door_front_r") }), 165.0f, 300.0f);
		TryAddPart(TEXT("HeadlightL"), FString::Printf(TEXT("SM_Headlight_L_%s"),  *FolderName), FVector(FrontX, -HalfY * 0.75, LightZ), FindMatchingBone({ TEXT("headlight_l") }), 140.0f, 200.0f);
		TryAddPart(TEXT("HeadlightR"), FString::Printf(TEXT("SM_Headlight_R_%s"),  *FolderName), FVector(FrontX,  HalfY * 0.75, LightZ), FindMatchingBone({ TEXT("headlight_r") }), 140.0f, 200.0f);
		TryAddPart(TEXT("TaillightL"), FString::Printf(TEXT("SM_Taillight_L_%s"),  *FolderName), FVector(RearX,  -HalfY * 0.75, LightZ), FindMatchingBone({ TEXT("taillight_l") }), 140.0f, 200.0f);
		TryAddPart(TEXT("TaillightR"), FString::Printf(TEXT("SM_Taillight_R_%s"),  *FolderName), FVector(RearX,   HalfY * 0.75, LightZ), FindMatchingBone({ TEXT("taillight_r") }), 140.0f, 200.0f);

		if (WheelMounts.Num() >= 4)
		{
			TryAddPart(TEXT("WheelFL"), FString::Printf(TEXT("SM_Wheel_Front_L_%s"), *FolderName), WheelMounts[0].LocalOffset, FindMatchingBone({ TEXT("wheel_fl"), TEXT("wheel_front_l") }), 135.0f, 380.0f);
			TryAddPart(TEXT("WheelFR"), FString::Printf(TEXT("SM_Wheel_Front_R_%s"), *FolderName), WheelMounts[1].LocalOffset, FindMatchingBone({ TEXT("wheel_fr"), TEXT("wheel_front_r") }), 135.0f, 380.0f);
			TryAddPart(TEXT("WheelRL"), FString::Printf(TEXT("SM_Wheel_Rear_L_%s"),  *FolderName), WheelMounts[2].LocalOffset, FindMatchingBone({ TEXT("wheel_rl"), TEXT("wheel_rear_l")  }), 135.0f, 380.0f);
			TryAddPart(TEXT("WheelRR"), FString::Printf(TEXT("SM_Wheel_Rear_R_%s"),  *FolderName), WheelMounts[3].LocalOffset, FindMatchingBone({ TEXT("wheel_rr"), TEXT("wheel_rear_r")  }), 135.0f, 380.0f);
		}

		return Profile;
	}

	/** 关闭 CitySample 玻璃 <25m 距离隐形淡出，并提升正面/侧面车窗在俯视视角下的清晰度 */
	bool ConfigureCitySampleGlassMaterials(FString& OutError)
	{
		if (UMaterialFunction* RampFn = LoadObject<UMaterialFunction>(nullptr, TEXT("/Game/Vehicle/Material/MaterialFunction/DistanceRampOpacity.DistanceRampOpacity")))
		{
			TArray<FString> ConstSummary;
			for (UMaterialExpression* Expr : RampFn->GetExpressions())
			{
				if (const UMaterialExpressionConstant* ConstExpr = Cast<UMaterialExpressionConstant>(Expr))
				{
					ConstSummary.Add(FString::Printf(TEXT("%.2f(%s)"), ConstExpr->R, *ConstExpr->Desc));
				}
			}
			UE_LOG(LogVehicleKinematicsSetup, Log, TEXT("[GLASS] DistanceRampOpacity 内部常量数=%d: %s"),
				ConstSummary.Num(), *FString::Join(ConstSummary, TEXT(", ")));
		}

		struct FGlassMITarget
		{
			const TCHAR* ObjectPath;
			bool bBoostWindowTint;
			float TargetOpacityFacing;
		};
		const FGlassMITarget Targets[] = {
			{ TEXT("/Game/Vehicle/Material/MI/MI_Veh_Glass_Windshield.MI_Veh_Glass_Windshield"), true,  0.36f },
			{ TEXT("/Game/Vehicle/Material/MI/MI_Veh_Glass_Window.MI_Veh_Glass_Window"),         true,  0.42f },
			{ TEXT("/Game/Vehicle/Material/MI/MI_Veh_Glass.MI_Veh_Glass"),                       false, 0.45f },
		};

		for (const FGlassMITarget& Target : Targets)
		{
			UMaterialInstanceConstant* MI = LoadObject<UMaterialInstanceConstant>(nullptr, Target.ObjectPath);
			if (!MI)
			{
				OutError = FString::Printf(TEXT("无法加载玻璃材质实例: %s"), Target.ObjectPath);
				return false;
			}

			TArray<FString> ModifiedParams;
			TArray<FMaterialParameterInfo> SwitchInfos;
			TArray<FGuid> SwitchGuids;
			MI->GetAllStaticSwitchParameterInfo(SwitchInfos, SwitchGuids);
			for (const FMaterialParameterInfo& Info : SwitchInfos)
			{
				const FString Lower = Info.Name.ToString().ToLower();
				if (Lower.Contains(TEXT("distance")) || Lower.Contains(TEXT("ramp")))
				{
					MI->SetStaticSwitchParameterValueEditorOnly(Info, false);
					ModifiedParams.Add(FString::Printf(TEXT("Switch:%s=false"), *Info.Name.ToString()));
				}
			}

			TArray<FMaterialParameterInfo> ScalarInfos;
			TArray<FGuid> ScalarGuids;
			MI->GetAllScalarParameterInfo(ScalarInfos, ScalarGuids);
			for (const FMaterialParameterInfo& Info : ScalarInfos)
			{
				const FString Lower = Info.Name.ToString().ToLower();
				if (Lower == TEXT("fade length") || Lower == TEXT("fadelength"))
				{
					MI->SetScalarParameterValueEditorOnly(Info, 1.0f);
					ModifiedParams.Add(FString::Printf(TEXT("Scalar:%s=1.0"), *Info.Name.ToString()));
				}
				else if (Lower == TEXT("fade offset") || Lower == TEXT("fadeoffset"))
				{
					MI->SetScalarParameterValueEditorOnly(Info, 0.0f);
					ModifiedParams.Add(FString::Printf(TEXT("Scalar:%s=0.0"), *Info.Name.ToString()));
				}
				else if (Target.bBoostWindowTint && (Lower == TEXT("opacity facing") || Lower == TEXT("opacityfacing")))
				{
					MI->SetScalarParameterValueEditorOnly(Info, Target.TargetOpacityFacing);
					ModifiedParams.Add(FString::Printf(TEXT("Scalar:%s=%.2f"), *Info.Name.ToString(), Target.TargetOpacityFacing));
				}
				else if (Target.bBoostWindowTint && (Lower == TEXT("opacity edge") || Lower == TEXT("opacityedge")))
				{
					MI->SetScalarParameterValueEditorOnly(Info, 0.82f);
					ModifiedParams.Add(FString::Printf(TEXT("Scalar:%s=0.82"), *Info.Name.ToString()));
				}
				else if (Target.bBoostWindowTint && Lower == TEXT("roughness"))
				{
					MI->SetScalarParameterValueEditorOnly(Info, 0.05f);
					ModifiedParams.Add(FString::Printf(TEXT("Scalar:%s=0.05"), *Info.Name.ToString()));
				}
			}

			if (Target.bBoostWindowTint)
			{
				TArray<FMaterialParameterInfo> VecInfos;
				TArray<FGuid> VecGuids;
				MI->GetAllVectorParameterInfo(VecInfos, VecGuids);
				for (const FMaterialParameterInfo& Info : VecInfos)
				{
					const FString Lower = Info.Name.ToString().ToLower();
					if (Lower == TEXT("tint facing") || Lower == TEXT("tintfacing") || Lower == TEXT("tint"))
					{
						MI->SetVectorParameterValueEditorOnly(Info, FLinearColor(0.30f, 0.36f, 0.42f, 1.0f));
						ModifiedParams.Add(FString::Printf(TEXT("Vector:%s"), *Info.Name.ToString()));
					}
					else if (Lower == TEXT("tint edge") || Lower == TEXT("tintedge"))
					{
						MI->SetVectorParameterValueEditorOnly(Info, FLinearColor(0.14f, 0.18f, 0.24f, 1.0f));
						ModifiedParams.Add(FString::Printf(TEXT("Vector:%s"), *Info.Name.ToString()));
					}
				}
			}

			MI->UpdateStaticPermutation();
			MI->PostEditChange();
			MI->MarkPackageDirty();
			if (!SaveAssetPackage(MI, OutError))
			{
				return false;
			}

			UE_LOG(LogVehicleKinematicsSetup, Log, TEXT("[GLASS OK] %s | 已调整参数 (%d): %s"),
				*MI->GetName(), ModifiedParams.Num(), *FString::Join(ModifiedParams, TEXT(", ")));
		}
		return true;
	}
}

bool FVehicleMeshSplitter::SplitBodyAndMeasureWheels(
	const FMeshDescription& SourceMesh,
	FMeshDescription& OutBodyMesh,
	FMeshDescription* OutFrontRightWheelMesh,
	FVehicleMeshSplitReport& OutReport,
	FString& OutError)
{
	OutReport = FVehicleMeshSplitReport();

	FStaticMeshAttributes SrcAttrs(const_cast<FMeshDescription&>(SourceMesh));
	TVertexAttributesConstRef<FVector3f> SrcPositions = SrcAttrs.GetVertexPositions();
	TPolygonGroupAttributesConstRef<FName> SrcSlotNames = SrcAttrs.GetPolygonGroupMaterialSlotNames();

	struct FPolyInfo
	{
		FPolygonID PolyID;
		FPolygonGroupID GroupID;
		FBox Bounds = FBox(ForceInit);
		FVector Center = FVector::ZeroVector;
		bool bIsTireOrRim = false;
		bool bIsTrimDark = false;
	};

	TArray<FPolyInfo> Polys;
	FBox OverallBox(ForceInit);
	FBox WheelGroupBox(ForceInit);

	for (const FPolygonID PolyID : SourceMesh.Polygons().GetElementIDs())
	{
		const FPolygonGroupID GroupID = SourceMesh.GetPolygonPolygonGroup(PolyID);
		const FName SlotName = SrcSlotNames[GroupID];

		FPolyInfo Info;
		Info.PolyID = PolyID;
		Info.GroupID = GroupID;
		Info.bIsTireOrRim = IsWheelTireOrRimSlot(SlotName);
		Info.bIsTrimDark = IsBrakeDiscBackingSlot(SlotName);

		TArray<FVertexInstanceID> Insts;
		SourceMesh.GetPolygonVertexInstances(PolyID, Insts);
		FVector SumPos = FVector::ZeroVector;
		int32 Count = 0;
		for (const FVertexInstanceID InstID : Insts)
		{
			const FVector Pos(SrcPositions[SourceMesh.GetVertexInstanceVertex(InstID)]);
			Info.Bounds += Pos;
			OverallBox += Pos;
			SumPos += Pos;
			++Count;
		}
		if (Count > 0)
		{
			Info.Center = SumPos / static_cast<double>(Count);
			if (Info.bIsTireOrRim)
			{
				WheelGroupBox += Info.Bounds;
			}
			Polys.Add(MoveTemp(Info));
		}
	}

	if (Polys.IsEmpty() || !OverallBox.IsValid || !WheelGroupBox.IsValid)
	{
		OutError = TEXT("源网格无有效多边形或找不到 WheelRubber/WheelRim 材质槽多边形");
		return false;
	}

	OutReport.OverallBounds = OverallBox;
	const FVector OverallSize = OverallBox.GetSize();
	if (OverallSize.X <= OverallSize.Y)
	{
		OutError = FString::Printf(
			TEXT("车型坐标系异常：期望 +X 朝前 (SizeX > SizeY)，但实测 Size=(%.1f, %.1f, %.1f) cm"),
			OverallSize.X, OverallSize.Y, OverallSize.Z);
		return false;
	}

	// 四象限聚类定位 4 个车轮（象限顺序：0=FL(X+Y-), 1=FR(X+Y+), 2=RL(X-Y-), 3=RR(X-Y+)）
	const FVector SplitMid = WheelGroupBox.GetCenter();
	FBox QuadBoxes[4] = { FBox(ForceInit), FBox(ForceInit), FBox(ForceInit), FBox(ForceInit) };
	for (const FPolyInfo& P : Polys)
	{
		if (!P.bIsTireOrRim)
		{
			continue;
		}
		const int32 QIdx = (P.Center.X >= SplitMid.X ? 0 : 2) + (P.Center.Y >= SplitMid.Y ? 1 : 0);
		QuadBoxes[QIdx] += P.Bounds;
	}

	for (int32 q = 0; q < 4; ++q)
	{
		if (!QuadBoxes[q].IsValid)
		{
			OutError = FString::Printf(TEXT("象限 %d 未检测到车轮几何体"), q);
			return false;
		}
	}

	// 计算精准实测轮心（利用左右轮对称平均消除三角化偏心，半径 R = 0.25*(SizeX+SizeZ)）
	FVector QuadCenters[4];
	float QuadRadii[4];
	float QuadWidths[4];
	for (int32 q = 0; q < 4; ++q)
	{
		QuadCenters[q] = QuadBoxes[q].GetCenter();
		const FVector QSize = QuadBoxes[q].GetSize();
		QuadRadii[q] = static_cast<float>(0.25 * (QSize.X + QSize.Z));
		QuadWidths[q] = static_cast<float>(QSize.Y);
	}

	const float AvgRadius = 0.25f * (QuadRadii[0] + QuadRadii[1] + QuadRadii[2] + QuadRadii[3]);
	const float AvgWidth = 0.25f * (QuadWidths[0] + QuadWidths[1] + QuadWidths[2] + QuadWidths[3]);
	const float FrontX = static_cast<float>(0.5 * (QuadCenters[0].X + QuadCenters[1].X));
	const float RearX = static_cast<float>(0.5 * (QuadCenters[2].X + QuadCenters[3].X));
	const float TrackHalfY = static_cast<float>(0.25 * (
		FMath::Abs(QuadCenters[0].Y) + FMath::Abs(QuadCenters[1].Y) +
		FMath::Abs(QuadCenters[2].Y) + FMath::Abs(QuadCenters[3].Y)));
	const float WheelCenterZ = static_cast<float>(0.25 * (
		QuadCenters[0].Z + QuadCenters[1].Z + QuadCenters[2].Z + QuadCenters[3].Z));

	OutReport.BaseWheelRadiusCm = AvgRadius;
	OutReport.BaseWheelWidthCm = AvgWidth;

	const FVector SymCenters[4] = {
		FVector(FrontX, -TrackHalfY, WheelCenterZ),
		FVector(FrontX,  TrackHalfY, WheelCenterZ),
		FVector(RearX,  -TrackHalfY, WheelCenterZ),
		FVector(RearX,   TrackHalfY, WheelCenterZ)
	};
	for (int32 q = 0; q < 4; ++q)
	{
		FVehicleWheelMount Mount;
		Mount.LocalOffset = SymCenters[q];
		Mount.RadiusCm = AvgRadius;
		Mount.WidthCm = AvgWidth;
		Mount.bSteerable = (q < 2); // 前两轮允许转向
		Mount.bRightSide = (SymCenters[q].Y > 0.0);
		OutReport.WheelMounts.Add(Mount);
	}

	// 判断每个多边形属于哪一个轮子（包含内侧刹车盘 TrimDark 圆柱，严防误切轮拱眉 TrimDark）
	auto ClassifyWheelIndex = [&](const FPolyInfo& P) -> int32
	{
		if (P.bIsTireOrRim)
		{
			return (P.Center.X >= SplitMid.X ? 0 : 2) + (P.Center.Y >= SplitMid.Y ? 1 : 0);
		}
		if (P.bIsTrimDark)
		{
			const int32 q = (P.Center.X >= SplitMid.X ? 0 : 2) + (P.Center.Y >= SplitMid.Y ? 1 : 0);
			const FVector& WC = SymCenters[q];
			TArray<FVertexInstanceID> Insts;
			SourceMesh.GetPolygonVertexInstances(P.PolyID, Insts);
			bool bAllVertsInsideBrakeDisc = !Insts.IsEmpty();
			for (const FVertexInstanceID InstID : Insts)
			{
				const FVector Pos(SrcPositions[SourceMesh.GetVertexInstanceVertex(InstID)]);
				const double Dx = Pos.X - WC.X;
				const double Dz = Pos.Z - WC.Z;
				const double Dy = FMath::Abs(Pos.Y - WC.Y);
				const double RadialSq = Dx * Dx + Dz * Dz;
				if (RadialSq > FMath::Square(AvgRadius * 0.68) || Dy > AvgWidth * 0.56)
				{
					bAllVertsInsideBrakeDisc = false;
					break;
				}
			}
			if (bAllVertsInsideBrakeDisc)
			{
				return q;
			}
		}
		return INDEX_NONE;
	};

	// 1) 生成无轮车身 MeshDescription
	OutBodyMesh = SourceMesh;
	TArray<FPolygonID> BodyPolysToDelete;
	for (const FPolyInfo& P : Polys)
	{
		if (ClassifyWheelIndex(P) != INDEX_NONE)
		{
			BodyPolysToDelete.Add(P.PolyID);
		}
	}
	OutReport.RemovedWheelPolyCount = BodyPolysToDelete.Num();
	OutBodyMesh.DeletePolygons(BodyPolysToDelete);
	FElementIDRemappings BodyRemappings;
	OutBodyMesh.Compact(BodyRemappings);

	OutReport.RemainingBodyPolyCount = OutBodyMesh.Polygons().Num();
	{
		FStaticMeshAttributes BodyAttrs(OutBodyMesh);
		TPolygonGroupAttributesConstRef<FName> BodySlots = BodyAttrs.GetPolygonGroupMaterialSlotNames();
		int32 ResidualWheelPolys = 0;
		for (const FPolygonID PolyID : OutBodyMesh.Polygons().GetElementIDs())
		{
			if (IsWheelTireOrRimSlot(BodySlots[OutBodyMesh.GetPolygonPolygonGroup(PolyID)]))
			{
				++ResidualWheelPolys;
			}
		}
		OutReport.RemainingWheelSlotPolyCount = ResidualWheelPolys;
	}

	// 2) 可选：提取右前轮（象限 1: X+, Y+）作为共享中心车轮资产
	if (OutFrontRightWheelMesh)
	{
		*OutFrontRightWheelMesh = SourceMesh;
		TArray<FPolygonID> NonFRWheelPolys;
		for (const FPolyInfo& P : Polys)
		{
			if (ClassifyWheelIndex(P) != 1)
			{
				NonFRWheelPolys.Add(P.PolyID);
			}
		}
		OutFrontRightWheelMesh->DeletePolygons(NonFRWheelPolys);
		FElementIDRemappings WheelRemappings;
		OutFrontRightWheelMesh->Compact(WheelRemappings);

		if (OutFrontRightWheelMesh->Polygons().Num() == 0)
		{
			OutError = TEXT("提取右前轮后多边形数量为 0");
			return false;
		}

		// 将右前轮真实包围盒中心平移至绝对原点 (0,0,0)
		FStaticMeshAttributes WheelAttrs(*OutFrontRightWheelMesh);
		TVertexAttributesRef<FVector3f> WheelPositions = WheelAttrs.GetVertexPositions();
		TPolygonGroupAttributesConstRef<FName> WheelSlots = WheelAttrs.GetPolygonGroupMaterialSlotNames();

		FBox FRBox(ForceInit);
		for (const FVertexID VertID : OutFrontRightWheelMesh->Vertices().GetElementIDs())
		{
			FRBox += FVector(WheelPositions[VertID]);
		}
		const FVector3f CenterOffset(FRBox.GetCenter());
		for (const FVertexID VertID : OutFrontRightWheelMesh->Vertices().GetElementIDs())
		{
			WheelPositions[VertID] -= CenterOffset;
		}

		// 校验外侧合金轮毂是否朝向 +Y；若朝向 -Y，则整轮绕 Z 轴翻转 180°（含法线与切线）
		double RimYSum = 0.0;
		int32 RimVertCount = 0;
		for (const FPolygonID PolyID : OutFrontRightWheelMesh->Polygons().GetElementIDs())
		{
			const FName SlotName = WheelSlots[OutFrontRightWheelMesh->GetPolygonPolygonGroup(PolyID)];
			if (IsWheelRimSlot(SlotName))
			{
				TArray<FVertexInstanceID> Insts;
				OutFrontRightWheelMesh->GetPolygonVertexInstances(PolyID, Insts);
				for (const FVertexInstanceID InstID : Insts)
				{
					const FVertexID VertID = OutFrontRightWheelMesh->GetVertexInstanceVertex(InstID);
					RimYSum += WheelPositions[VertID].Y;
					++RimVertCount;
				}
			}
		}

		if (RimVertCount > 0 && (RimYSum / static_cast<double>(RimVertCount)) < 0.0)
		{
			for (const FVertexID VertID : OutFrontRightWheelMesh->Vertices().GetElementIDs())
			{
				WheelPositions[VertID].X = -WheelPositions[VertID].X;
				WheelPositions[VertID].Y = -WheelPositions[VertID].Y;
			}
			TVertexInstanceAttributesRef<FVector3f> Normals = WheelAttrs.GetVertexInstanceNormals();
			TVertexInstanceAttributesRef<FVector3f> Tangents = WheelAttrs.GetVertexInstanceTangents();
			for (const FVertexInstanceID InstID : OutFrontRightWheelMesh->VertexInstances().GetElementIDs())
			{
				Normals[InstID].X = -Normals[InstID].X;
				Normals[InstID].Y = -Normals[InstID].Y;
				Tangents[InstID].X = -Tangents[InstID].X;
				Tangents[InstID].Y = -Tangents[InstID].Y;
			}
		}
	}

	return true;
}

bool FVehicleMeshSplitter::ValidateCenteredWheelMesh(
	const FMeshDescription& WheelMesh,
	float& OutRadiusCm,
	float& OutWidthCm,
	float& OutRimAvgY,
	FString& OutError)
{
	FStaticMeshAttributes Attrs(const_cast<FMeshDescription&>(WheelMesh));
	TVertexAttributesConstRef<FVector3f> Positions = Attrs.GetVertexPositions();
	TPolygonGroupAttributesConstRef<FName> SlotNames = Attrs.GetPolygonGroupMaterialSlotNames();

	FBox Box(ForceInit);
	for (const FVertexID VertID : WheelMesh.Vertices().GetElementIDs())
	{
		Box += FVector(Positions[VertID]);
	}
	if (!Box.IsValid)
	{
		OutError = TEXT("车轮网格包围盒无效");
		return false;
	}

	const FVector Center = Box.GetCenter();
	const FVector Size = Box.GetSize();
	OutRadiusCm = static_cast<float>(0.25 * (Size.X + Size.Z));
	OutWidthCm = static_cast<float>(Size.Y);

	if (Center.Size() > 0.5)
	{
		OutError = FString::Printf(TEXT("车轮轴心偏离原点 (%.3f, %.3f, %.3f) cm"), Center.X, Center.Y, Center.Z);
		return false;
	}

	double RimYSum = 0.0;
	int32 RimVertCount = 0;
	for (const FPolygonID PolyID : WheelMesh.Polygons().GetElementIDs())
	{
		const FName SlotName = SlotNames[WheelMesh.GetPolygonPolygonGroup(PolyID)];
		if (IsWheelRimSlot(SlotName))
		{
			TArray<FVertexInstanceID> Insts;
			WheelMesh.GetPolygonVertexInstances(PolyID, Insts);
			for (const FVertexInstanceID InstID : Insts)
			{
				RimYSum += Positions[WheelMesh.GetVertexInstanceVertex(InstID)].Y;
				++RimVertCount;
			}
		}
	}
	if (RimVertCount == 0)
	{
		OutError = TEXT("车轮网格中未找到 WheelRim 多边形");
		return false;
	}
	OutRimAvgY = static_cast<float>(RimYSum / static_cast<double>(RimVertCount));
	if (OutRimAvgY <= 0.0f)
	{
		OutError = FString::Printf(TEXT("车轮外侧轮毂未朝向 +Y (平均 Y=%.3f)"), OutRimAvgY);
		return false;
	}
	return true;
}

#endif // WITH_EDITOR

UVehicleKinematicsSetupCommandlet::UVehicleKinematicsSetupCommandlet()
{
	IsClient = false;
	IsServer = false;
	IsEditor = true;
	LogToConsole = true;
}

int32 UVehicleKinematicsSetupCommandlet::Main(const FString& Params)
{
#if WITH_EDITOR
	if (Params.Contains(TEXT("SetupCitySampleVehicles")))
	{
		return SetupCitySampleVehicles();
	}
	UE_LOG(LogVehicleKinematicsSetup, Log, TEXT("=== 开始执行 VehicleKinematicsSetupCommandlet (路线 C: 车身 ISM + 独立车轮 ISM) ==="));

	FString ErrorMsg;
	FAssetRegistryModule& AssetRegistryModule = FModuleManager::LoadModuleChecked<FAssetRegistryModule>(TEXT("AssetRegistry"));

	// =========================================================================
	// 阶段 A：清理 CNVehicleKit 材质与整车 Mesh 的旧 2A WPO 注入及废弃目录
	// =========================================================================
	int32 CleanedMatCount = 0;
	int32 RestoredMeshCount = 0;
	{
		TArray<FAssetData> KitAssets;
		AssetRegistryModule.Get().GetAssetsByPath(FName(CNVehicleKitMeshPath), KitAssets, /*bRecursive=*/false);

		for (const FAssetData& Data : KitAssets)
		{
			if (Data.AssetClassPath == UMaterial::StaticClass()->GetClassPathName())
			{
				if (UMaterial* Mat = Cast<UMaterial>(Data.GetAsset()))
				{
					bool bModified = false;
					if (!CleanupKinematicsWPOFromMaterial(Mat, bModified, ErrorMsg))
					{
						UE_LOG(LogVehicleKinematicsSetup, Error, TEXT("%s"), *ErrorMsg);
						return 1;
					}
					if (bModified)
					{
						++CleanedMatCount;
						UE_LOG(LogVehicleKinematicsSetup, Log, TEXT("  [清理材质 WPO] %s"), *Mat->GetName());
					}
				}
			}
		}

		for (const FAssetData& Data : KitAssets)
		{
			if (Data.AssetClassPath == UStaticMesh::StaticClass()->GetClassPathName())
			{
				const FString Name = Data.AssetName.ToString();
				if (Name.StartsWith(TEXT("SM_CNVeh_")) && !Name.Contains(TEXT("_Mod_")))
				{
					if (UStaticMesh* Mesh = Cast<UStaticMesh>(Data.GetAsset()))
					{
						bool bModified = false;
						if (!RestoreOriginalVehicleStaticMesh(Mesh, bModified, ErrorMsg))
						{
							UE_LOG(LogVehicleKinematicsSetup, Error, TEXT("还原原版整车失败 [%s]: %s"), *Mesh->GetName(), *ErrorMsg);
							return 1;
						}
						if (bModified)
						{
							++RestoredMeshCount;
							UE_LOG(LogVehicleKinematicsSetup, Log, TEXT("  [还原整车 LOD/材质] %s"), *Mesh->GetName());
						}
					}
				}
			}
		}

		// 删除废弃的 Content/TrafficSim/VehicleKinematics 目录（旧 MF_VehicleKinematicsWPO 与 MI_*_WPO_On/Off）
		const FString LegacyWpoDir = FPaths::Combine(FPaths::ProjectContentDir(), TEXT("TrafficSim/VehicleKinematics"));
		if (FPaths::DirectoryExists(LegacyWpoDir))
		{
			CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS);
			if (IFileManager::Get().DeleteDirectory(*LegacyWpoDir, /*RequireExists=*/false, /*Tree=*/true))
			{
				UE_LOG(LogVehicleKinematicsSetup, Log, TEXT("  [已清理废弃 WPO 目录] %s"), *LegacyWpoDir);
			}
			else
			{
				UE_LOG(LogVehicleKinematicsSetup, Warning, TEXT("部分旧 WPO 文件可能被占用未能删除: %s"), *LegacyWpoDir);
			}
		}
	}

	// =========================================================================
	// 阶段 B：从 SM_CNVeh_Sedan 无损提取共享中心车轮 SM_CNVeh_Wheel
	// =========================================================================
	UStaticMesh* SedanMesh = LoadObject<UStaticMesh>(nullptr, TEXT("/Game/Blender2UE/CNVehicleKit/Meshes/SM_CNVeh_Sedan.SM_CNVeh_Sedan"));
	if (!SedanMesh)
	{
		UE_LOG(LogVehicleKinematicsSetup, Error, TEXT("找不到基准车型 /Game/Blender2UE/CNVehicleKit/Meshes/SM_CNVeh_Sedan"));
		return 1;
	}
	const FMeshDescription* SedanMeshDesc = SedanMesh->GetMeshDescription(0);
	if (!SedanMeshDesc)
	{
		UE_LOG(LogVehicleKinematicsSetup, Error, TEXT("SM_CNVeh_Sedan 缺少 LOD0 MeshDescription"));
		return 1;
	}

	FMeshDescription SedanBodyDesc;
	FMeshDescription SharedWheelDesc;
	FVehicleMeshSplitReport SedanReport;
	if (!FVehicleMeshSplitter::SplitBodyAndMeasureWheels(*SedanMeshDesc, SedanBodyDesc, &SharedWheelDesc, SedanReport, ErrorMsg))
	{
		UE_LOG(LogVehicleKinematicsSetup, Error, TEXT("从 SM_CNVeh_Sedan 提取共享车轮失败: %s"), *ErrorMsg);
		return 1;
	}

	float WheelMeshRadiusCm = 33.0f;
	float WheelMeshWidthCm = 22.0f;
	float WheelRimAvgY = 0.0f;
	if (!FVehicleMeshSplitter::ValidateCenteredWheelMesh(SharedWheelDesc, WheelMeshRadiusCm, WheelMeshWidthCm, WheelRimAvgY, ErrorMsg))
	{
		UE_LOG(LogVehicleKinematicsSetup, Error, TEXT("共享车轮几何校验失败: %s"), *ErrorMsg);
		return 1;
	}

	UStaticMesh* SharedWheelMesh = BuildSeparatedStaticMeshAsset(SharedWheelAssetPath, SharedWheelDesc, SedanMesh, /*bDisableCollision=*/true, ErrorMsg);
	if (!SharedWheelMesh)
	{
		UE_LOG(LogVehicleKinematicsSetup, Error, TEXT("保存共享车轮失败: %s"), *ErrorMsg);
		return 1;
	}

	UE_LOG(LogVehicleKinematicsSetup, Log,
		TEXT("[SHARED WHEEL OK] %s | Radius=%.2f cm | Width=%.2f cm | RimAvgY=+%.2f cm (轴心严格居中，外毂朝+Y)"),
		SharedWheelAssetPath, WheelMeshRadiusCm, WheelMeshWidthCm, WheelRimAvgY);

	// =========================================================================
	// 阶段 C + D：无损拆出 14 辆无轮车身，并创建/更新 14 个车型 DA 与 DA_TrafficConfig
	// =========================================================================
	UMassEntityConfigAsset* ParentEntityConfig = LoadObject<UMassEntityConfigAsset>(nullptr, LegacyEntityParentPath);
	UMassEntityConfigAsset* LegacyTemplateCar = LoadObject<UMassEntityConfigAsset>(nullptr, LegacyTemplateCarPath);
	if (!ParentEntityConfig)
	{
		UE_LOG(LogVehicleKinematicsSetup, Error, TEXT("无法加载父类资产 %s"), LegacyEntityParentPath);
		return 1;
	}

	if (LegacyTemplateCar)
	{
		UE_LOG(LogVehicleKinematicsSetup, Log, TEXT("参考旧车型 [%s] Trait 清单 (Parent=%s):"),
			*LegacyTemplateCar->GetName(),
			LegacyTemplateCar->GetConfig().GetParent() ? *LegacyTemplateCar->GetConfig().GetParent()->GetName() : TEXT("None"));
		for (const UMassEntityTraitBase* Trait : LegacyTemplateCar->GetConfig().GetTraits())
		{
			UE_LOG(LogVehicleKinematicsSetup, Log, TEXT("  - Trait: %s"), Trait ? *Trait->GetClass()->GetName() : TEXT("Null"));
		}
	}

	TArray<FMassSpawnedEntityType> DefaultTrafficFleet;

	for (const FCNVehiclePresetSpec& Preset : GCNVehiclePresets)
	{
		const FString SrcMeshObjPath = FString::Printf(TEXT("%s/%s.%s"), CNVehicleKitMeshPath, Preset.MeshName, Preset.MeshName);
		UStaticMesh* SrcMesh = LoadObject<UStaticMesh>(nullptr, *SrcMeshObjPath);
		if (!SrcMesh || !SrcMesh->GetMeshDescription(0))
		{
			UE_LOG(LogVehicleKinematicsSetup, Error, TEXT("无法加载源车型 StaticMesh: %s"), *SrcMeshObjPath);
			return 1;
		}

		FMeshDescription BodyMeshDesc;
		FVehicleMeshSplitReport SplitReport;
		if (!FVehicleMeshSplitter::SplitBodyAndMeasureWheels(*SrcMesh->GetMeshDescription(0), BodyMeshDesc, nullptr, SplitReport, ErrorMsg))
		{
			UE_LOG(LogVehicleKinematicsSetup, Error, TEXT("拆分车身失败 [%s]: %s"), Preset.MeshName, *ErrorMsg);
			return 1;
		}
		if (SplitReport.RemainingWheelSlotPolyCount != 0)
		{
			UE_LOG(LogVehicleKinematicsSetup, Error, TEXT("车身 [%s] 仍残留 %d 个车轮多边形"), Preset.MeshName, SplitReport.RemainingWheelSlotPolyCount);
			return 1;
		}

		const FString BodyMeshName = FString::Printf(TEXT("%s_Body"), Preset.MeshName);
		const FString BodyMeshObjPath = FString::Printf(TEXT("%s/%s.%s"), SeparatedMeshAssetDir, *BodyMeshName, *BodyMeshName);
		UStaticMesh* BodyMesh = BuildSeparatedStaticMeshAsset(BodyMeshObjPath, BodyMeshDesc, SrcMesh, /*bDisableCollision=*/false, ErrorMsg);
		if (!BodyMesh)
		{
			UE_LOG(LogVehicleKinematicsSetup, Error, TEXT("保存无轮车身失败 [%s]: %s"), *BodyMeshName, *ErrorMsg);
			return 1;
		}

		// 创建或加载 /Game/TrafficSim/Vehicles/DA_MassTraffic_CNVeh_*
		const FString DAPkgPath = FString::Printf(TEXT("%s/%s"), VehicleDataAssetDir, Preset.DataAssetName);
		const FString DAObjPath = FString::Printf(TEXT("%s.%s"), *DAPkgPath, Preset.DataAssetName);
		UPackage* DAPkg = CreatePackage(*DAPkgPath);
		DAPkg->FullyLoad();

		UMassEntityConfigAsset* VehConfig = FindObject<UMassEntityConfigAsset>(DAPkg, Preset.DataAssetName);
		if (!VehConfig && FPackageName::DoesPackageExist(DAPkgPath))
		{
			VehConfig = LoadObject<UMassEntityConfigAsset>(nullptr, *DAObjPath);
		}
		if (!VehConfig)
		{
			VehConfig = NewObject<UMassEntityConfigAsset>(DAPkg, FName(Preset.DataAssetName), RF_Public | RF_Standalone);
		}

		FMassEntityConfig& MutableCfg = VehConfig->GetMutableConfig();
		MutableCfg.SetParentAsset(*ParentEntityConfig);

		// 镜像旧参考模板上的非 Visualization / 非 Kinematics 独有 Trait（若有）
		if (LegacyTemplateCar)
		{
			for (const UMassEntityTraitBase* TemplateTrait : LegacyTemplateCar->GetConfig().GetTraits())
			{
				if (!TemplateTrait
					|| TemplateTrait->IsA<UMassVisualizationTrait>()
					|| TemplateTrait->IsA<UVehicleKinematicsTrait>())
				{
					continue;
				}
				if (!MutableCfg.FindTrait(TemplateTrait->GetClass()))
				{
					if (UMassEntityTraitBase* ClonedTrait = DuplicateObject<UMassEntityTraitBase>(TemplateTrait, VehConfig))
					{
						MutableCfg.AddTrait(*ClonedTrait);
					}
				}
			}
		}

		// 配置 UMassMovableVisualizationTrait（近景 [0,1) 用 *_Body，中远景 [1,4) 用原版一体整车）
		UMassVisualizationTrait* VisTrait = const_cast<UMassVisualizationTrait*>(
			Cast<UMassVisualizationTrait>(MutableCfg.FindTrait(UMassVisualizationTrait::StaticClass())));
		if (!VisTrait)
		{
			VisTrait = NewObject<UMassMovableVisualizationTrait>(VehConfig);
			MutableCfg.AddTrait(*VisTrait);
		}

		VisTrait->StaticMeshInstanceDesc.bUseTransformOffset = false;
		VisTrait->StaticMeshInstanceDesc.TransformOffset = FTransform::Identity;
		VisTrait->StaticMeshInstanceDesc.Meshes.Reset(2);

		FMassStaticMeshInstanceVisualizationMeshDesc& NearBodyDesc = VisTrait->StaticMeshInstanceDesc.Meshes.AddDefaulted_GetRef();
		NearBodyDesc.Mesh = BodyMesh;
		NearBodyDesc.MinLODSignificance = 0.0f;
		NearBodyDesc.MaxLODSignificance = 1.0f;
		NearBodyDesc.bCastShadows = true;
		NearBodyDesc.Mobility = EComponentMobility::Movable;
		NearBodyDesc.ISMComponentClass = UInstancedStaticMeshComponent::StaticClass();

		FMassStaticMeshInstanceVisualizationMeshDesc& FarCombinedDesc = VisTrait->StaticMeshInstanceDesc.Meshes.AddDefaulted_GetRef();
		FarCombinedDesc.Mesh = SrcMesh;
		FarCombinedDesc.MinLODSignificance = 1.0f;
		FarCombinedDesc.MaxLODSignificance = 4.0f;
		FarCombinedDesc.bCastShadows = true;
		FarCombinedDesc.Mobility = EComponentMobility::Movable;
		FarCombinedDesc.ISMComponentClass = UInstancedStaticMeshComponent::StaticClass();

		VisTrait->Params.LODRepresentation[EMassLOD::High] = EMassRepresentationType::StaticMeshInstance;
		VisTrait->Params.LODRepresentation[EMassLOD::Medium] = EMassRepresentationType::StaticMeshInstance;
		VisTrait->Params.LODRepresentation[EMassLOD::Low] = EMassRepresentationType::StaticMeshInstance;
		VisTrait->Params.LODRepresentation[EMassLOD::Off] = EMassRepresentationType::None;

		VisTrait->LODParams.BaseLODDistance[EMassLOD::High] = 0.0f;
		VisTrait->LODParams.BaseLODDistance[EMassLOD::Medium] = 4500.0f;
		VisTrait->LODParams.BaseLODDistance[EMassLOD::Low] = 11000.0f;
		VisTrait->LODParams.BaseLODDistance[EMassLOD::Off] = 35000.0f;

		VisTrait->LODParams.VisibleLODDistance[EMassLOD::High] = 0.0f;
		VisTrait->LODParams.VisibleLODDistance[EMassLOD::Medium] = 5500.0f;
		VisTrait->LODParams.VisibleLODDistance[EMassLOD::Low] = 13000.0f;
		VisTrait->LODParams.VisibleLODDistance[EMassLOD::Off] = 40000.0f;

		VisTrait->LODParams.LODMaxCount[EMassLOD::High] = 128;
		VisTrait->LODParams.LODMaxCount[EMassLOD::Medium] = 256;
		VisTrait->LODParams.LODMaxCount[EMassLOD::Low] = 512;
		VisTrait->LODParams.LODMaxCount[EMassLOD::Off] = MAX_int32;
		// 必须绑定 FMassCrowdTag::StaticStruct()，否则 UMassCrowdVisualizationLODProcessor 会跳过 PrepareExecution(Viewers) 导致车辆全员 Off 隐形
		VisTrait->LODParams.FilterTag = FMassCrowdTag::StaticStruct();

		// 配置 UVehicleKinematicsTrait（路线 C：绑定共享中心轮、实测 4 轮坐标与缩放）
		UVehicleKinematicsTrait* KinTrait = const_cast<UVehicleKinematicsTrait*>(
			Cast<UVehicleKinematicsTrait>(MutableCfg.FindTrait(UVehicleKinematicsTrait::StaticClass())));
		if (!KinTrait)
		{
			KinTrait = NewObject<UVehicleKinematicsTrait>(VehConfig);
			MutableCfg.AddTrait(*KinTrait);
		}
		KinTrait->WheelMesh = SharedWheelMesh;
		KinTrait->WheelMounts = SplitReport.WheelMounts;
		KinTrait->BaseWheelRadiusCm = WheelMeshRadiusCm;
		KinTrait->BaseWheelWidthCm = WheelMeshWidthCm;
		KinTrait->WheelRadiusCm = SplitReport.BaseWheelRadiusCm;
		KinTrait->MaxSteerAngleDeg = Preset.MaxSteerDeg;
		KinTrait->SuspensionPivotZCm = SplitReport.BaseWheelRadiusCm * 1.2f;
		KinTrait->WheelMaxLODSignificance = 1.0f;
		KinTrait->bCastWheelShadows = true;
		KinTrait->bEnableBodySuspension = true;

		VehConfig->MarkPackageDirty();
		FAssetRegistryModule::AssetCreated(VehConfig);
		if (!SaveAssetPackage(VehConfig, ErrorMsg))
		{
			UE_LOG(LogVehicleKinematicsSetup, Error, TEXT("保存车型 DA 失败 [%s]: %s"), Preset.DataAssetName, *ErrorMsg);
			return 1;
		}

		if (Preset.bInDefaultTrafficConfig)
		{
			FMassSpawnedEntityType& Entry = DefaultTrafficFleet.AddDefaulted_GetRef();
			Entry.EntityConfig = VehConfig;
			Entry.Proportion = Preset.SpawnProportion;
		}

		UE_LOG(LogVehicleKinematicsSetup, Log,
			TEXT("[SPLIT OK] %-24s | 移除轮面=%4d 留存车身面=%4d | 轮距=%.1f cm | 轴位=(%.1f, %.1f) R=%.1f W=%.1f -> %s"),
			Preset.MeshName,
			SplitReport.RemovedWheelPolyCount,
			SplitReport.RemainingBodyPolyCount,
			SplitReport.WheelMounts[1].LocalOffset.Y * 2.0,
			SplitReport.WheelMounts[0].LocalOffset.X,
			SplitReport.WheelMounts[2].LocalOffset.X,
			SplitReport.BaseWheelRadiusCm,
			SplitReport.BaseWheelWidthCm,
			Preset.DataAssetName);
	}

	// 更新 /Game/Map/TrafficJam/Zoo/DA_TrafficConfig.DA_TrafficConfig
	UTrafficSimulationConfig* TrafficConfig = LoadObject<UTrafficSimulationConfig>(nullptr, DefaultTrafficConfigPath);
	if (!TrafficConfig)
	{
		UE_LOG(LogVehicleKinematicsSetup, Error, TEXT("无法加载默认交通配置 %s"), DefaultTrafficConfigPath);
		return 1;
	}

	TrafficConfig->VehicleTypes = MoveTemp(DefaultTrafficFleet);
	TrafficConfig->bAutoCalibrateVehicleLengthFromMeshBounds = true;
	TrafficConfig->MarkPackageDirty();
	if (!SaveAssetPackage(TrafficConfig, ErrorMsg))
	{
		UE_LOG(LogVehicleKinematicsSetup, Error, TEXT("保存 DA_TrafficConfig 失败: %s"), *ErrorMsg);
		return 1;
	}

	UE_LOG(LogVehicleKinematicsSetup, Log,
		TEXT("=== VehicleKinematicsSetupCommandlet 执行完成：清理母材质=%d, 还原整车=%d, 拆出无轮车身=%d, DA_TrafficConfig 已切换为 %d 款 CNVehicleKit 城市主力车型 ==="),
		CleanedMatCount, RestoredMeshCount, UE_ARRAY_COUNT(GCNVehiclePresets), TrafficConfig->VehicleTypes.Num());
	return 0;
#else
	return 1;
#endif
}

#if WITH_EDITOR
int32 UVehicleKinematicsSetupCommandlet::SetupCitySampleVehicles()
{
	UE_LOG(LogVehicleKinematicsSetup, Log, TEXT("=== 开始执行 SetupCitySampleVehicles (迁移 6 款 CitySample 载具 -> 路线 C + 碰撞破坏档案) ==="));

	FString ErrorMsg;
	if (!ConfigureCitySampleGlassMaterials(ErrorMsg))
	{
		UE_LOG(LogVehicleKinematicsSetup, Error, TEXT("配置 CitySample 玻璃材质失败: %s"), *ErrorMsg);
		return 1;
	}

	UMassEntityConfigAsset* ParentEntityConfig = LoadObject<UMassEntityConfigAsset>(nullptr, LegacyEntityParentPath);
	UMassEntityConfigAsset* LegacyTemplateCar = LoadObject<UMassEntityConfigAsset>(nullptr, LegacyTemplateCarPath);
	if (!ParentEntityConfig)
	{
		UE_LOG(LogVehicleKinematicsSetup, Error, TEXT("无法加载父类资产 %s"), LegacyEntityParentPath);
		return 1;
	}

	TArray<FMassSpawnedEntityType> CitySampleFleet;

	for (const FCitySampleVehicleSpec& Spec : GCitySamplePresets)
	{
		const FString MeshDir = FString::Printf(TEXT("/Game/Vehicle/%s/Mesh"), Spec.FolderName);
		const FString SepDir = FString::Printf(TEXT("/Game/Vehicle/%s/Separated"), Spec.FolderName);

		// 1. 加载完整整车 StaticMesh 并验证朝向 (+X 朝前)
		const FString CombinedObjPath = FString::Printf(TEXT("%s/SM_%s.SM_%s"), *MeshDir, Spec.FolderName, Spec.FolderName);
		UStaticMesh* CombinedMesh = LoadObject<UStaticMesh>(nullptr, *CombinedObjPath);
		if (!CombinedMesh || !CombinedMesh->GetMeshDescription(0))
		{
			UE_LOG(LogVehicleKinematicsSetup, Error, TEXT("无法加载 CitySample 整车网格: %s"), *CombinedObjPath);
			return 1;
		}
		const FBox CombinedBox = CombinedMesh->GetBoundingBox();
		const FVector CombinedSize = CombinedBox.GetSize();
		if (CombinedSize.X <= CombinedSize.Y)
		{
			UE_LOG(LogVehicleKinematicsSetup, Error,
				TEXT("CitySample 车型 [%s] 朝向不符合 +X 朝前假设: Size=(%.1f, %.1f, %.1f) cm"),
				Spec.FolderName, CombinedSize.X, CombinedSize.Y, CombinedSize.Z);
			return 1;
		}

		// 2. 加载或自动拆出无轮车身 (*_No_Wheel)
		UStaticMesh* NoWheelMesh = nullptr;
		const FString OrigNoWheelPkg = FString::Printf(TEXT("%s/SM_%s_No_Wheel"), *MeshDir, Spec.FolderName);
		if (!Spec.bPreferSplitVanNoWheel && FPackageName::DoesPackageExist(OrigNoWheelPkg))
		{
			const FString OrigNoWheelObj = FString::Printf(TEXT("%s.SM_%s_No_Wheel"), *OrigNoWheelPkg, Spec.FolderName);
			NoWheelMesh = LoadObject<UStaticMesh>(nullptr, *OrigNoWheelObj);
		}
		if (!NoWheelMesh)
		{
			FMeshDescription SplitBodyDesc;
			FVehicleMeshSplitReport TmpSplit;
			if (!FVehicleMeshSplitter::SplitBodyAndMeasureWheels(*CombinedMesh->GetMeshDescription(0), SplitBodyDesc, nullptr, TmpSplit, ErrorMsg))
			{
				UE_LOG(LogVehicleKinematicsSetup, Error, TEXT("自动剥轮生成无轮车身失败 [%s]: %s"), Spec.FolderName, *ErrorMsg);
				return 1;
			}
			const FString GenNoWheelObj = FString::Printf(TEXT("%s/SM_%s_No_Wheel.SM_%s_No_Wheel"), *SepDir, Spec.FolderName, Spec.FolderName);
			NoWheelMesh = BuildSeparatedStaticMeshAsset(GenNoWheelObj, SplitBodyDesc, CombinedMesh, /*bDisableCollision=*/false, ErrorMsg);
			if (!NoWheelMesh)
			{
				UE_LOG(LogVehicleKinematicsSetup, Error, TEXT("保存自动拆出无轮车身失败 [%s]: %s"), Spec.FolderName, *ErrorMsg);
				return 1;
			}
		}

		// 3. 规范化单车原厂右前轮为居中 (0,0,0) 且外毂朝 +Y 的共享单轮资产
		const FString RawWheelObj = FString::Printf(TEXT("%s/SM_Wheel_Front_R_%s.SM_Wheel_Front_R_%s"), *MeshDir, Spec.FolderName, Spec.FolderName);
		UStaticMesh* RawWheelMesh = LoadObject<UStaticMesh>(nullptr, *RawWheelObj);
		if (!RawWheelMesh)
		{
			UE_LOG(LogVehicleKinematicsSetup, Error, TEXT("无法加载 CitySample 右前轮网格: %s"), *RawWheelObj);
			return 1;
		}
		UStaticMesh* CenteredWheelMesh = nullptr;
		float WheelRadiusCm = 35.0f;
		float WheelWidthCm = 24.0f;
		const FString CenteredWheelObj = FString::Printf(TEXT("%s/SM_%s_Wheel_Centered.SM_%s_Wheel_Centered"), *SepDir, Spec.FolderName, Spec.FolderName);
		if (!PrepareCenteredCitySampleWheel(RawWheelMesh, CenteredWheelObj, CenteredWheelMesh, WheelRadiusCm, WheelWidthCm, ErrorMsg))
		{
			UE_LOG(LogVehicleKinematicsSetup, Error, TEXT("居中车轮 [%s] 失败: %s"), Spec.FolderName, *ErrorMsg);
			return 1;
		}

		// 4. 加载可形变骨骼网格（内车架 SKM_Destructible_* -> 回退 SKM_Proxy_* -> SKM_*）与带车漆外壳（SKM_Exterior_*）
		USkeletalMesh* DestructibleMesh = nullptr;
		const FString DestrPkg = FString::Printf(TEXT("%s/SKM_Destructible_%s"), *MeshDir, Spec.FolderName);
		if (FPackageName::DoesPackageExist(DestrPkg))
		{
			DestructibleMesh = LoadObject<USkeletalMesh>(nullptr, *FString::Printf(TEXT("%s.SKM_Destructible_%s"), *DestrPkg, Spec.FolderName));
		}
		if (!DestructibleMesh)
		{
			const FString ProxySkmPkg = FString::Printf(TEXT("%s/SKM_Proxy_%s"), *MeshDir, Spec.FolderName);
			if (FPackageName::DoesPackageExist(ProxySkmPkg))
			{
				DestructibleMesh = LoadObject<USkeletalMesh>(nullptr, *FString::Printf(TEXT("%s.SKM_Proxy_%s"), *ProxySkmPkg, Spec.FolderName));
			}
		}
		if (!DestructibleMesh)
		{
			const FString FallbackSkmPkg = FString::Printf(TEXT("%s/SKM_%s"), *MeshDir, Spec.FolderName);
			if (FPackageName::DoesPackageExist(FallbackSkmPkg))
			{
				DestructibleMesh = LoadObject<USkeletalMesh>(nullptr, *FString::Printf(TEXT("%s.SKM_%s"), *FallbackSkmPkg, Spec.FolderName));
			}
		}

		USkeletalMesh* ExteriorDestructibleMesh = nullptr;
		{
			const FString ExtPkg = FString::Printf(TEXT("%s/SKM_Exterior_%s"), *MeshDir, Spec.FolderName);
			if (FPackageName::DoesPackageExist(ExtPkg))
			{
				ExteriorDestructibleMesh = LoadObject<USkeletalMesh>(nullptr, *FString::Printf(TEXT("%s.SKM_Exterior_%s"), *ExtPkg, Spec.FolderName));
			}
		}

		USkeletalMesh* WheelMeasSkel = DestructibleMesh;
		if (!WheelMeasSkel)
		{
			const FString SkmPkg = FString::Printf(TEXT("%s/SKM_%s"), *MeshDir, Spec.FolderName);
			if (FPackageName::DoesPackageExist(SkmPkg))
			{
				WheelMeasSkel = LoadObject<USkeletalMesh>(nullptr, *FString::Printf(TEXT("%s.SKM_%s"), *SkmPkg, Spec.FolderName));
			}
		}

		// 5. 测量精确 4 轮坐标
		TArray<FVehicleWheelMount> WheelMounts;
		FString WheelMeasureStrategy;
		if (!MeasureCitySampleWheelMounts(CombinedMesh, NoWheelMesh, WheelMeasSkel, WheelRadiusCm, WheelWidthCm, WheelMounts, WheelMeasureStrategy, ErrorMsg))
		{
			UE_LOG(LogVehicleKinematicsSetup, Error, TEXT("测量 4 轮坐标失败 [%s]: %s"), Spec.FolderName, *ErrorMsg);
			return 1;
		}

		// 5b. 加载非 Nanite 透明车窗与灯罩网格 (SM_All_Trans_* / SM_*_Trans)
		UStaticMesh* TransparentGlassMesh = nullptr;
		{
			const FString TransDir = FString::Printf(TEXT("%s/Transparent"), *MeshDir);
			const FString AllTransPkg = FString::Printf(TEXT("%s/SM_All_Trans_%s"), *TransDir, Spec.FolderName);
			if (FPackageName::DoesPackageExist(AllTransPkg))
			{
				TransparentGlassMesh = LoadObject<UStaticMesh>(nullptr, *FString::Printf(TEXT("%s.SM_All_Trans_%s"), *AllTransPkg, Spec.FolderName));
			}
			if (!TransparentGlassMesh)
			{
				const FString AltTransPkg = FString::Printf(TEXT("%s/SM_%s_Trans"), *TransDir, Spec.FolderName);
				if (FPackageName::DoesPackageExist(AltTransPkg))
				{
					TransparentGlassMesh = LoadObject<UStaticMesh>(nullptr, *FString::Printf(TEXT("%s.SM_%s_Trans"), *AltTransPkg, Spec.FolderName));
				}
			}
			if (!TransparentGlassMesh)
			{
				UE_LOG(LogVehicleKinematicsSetup, Error, TEXT("无法加载 CitySample 透明玻璃网格: %s"), *TransDir);
				return 1;
			}
		}

		// 6. 离线从整车腰线高度带 (Z ∈ [24%H, 54%H]) 烘焙 8 顶点 2D 碰撞凸包（自动剔除高位后视镜与圆角空气）
		TArray<FVector2D> BakedHull2D;
		float BakedRadiusCm = 0.0f;
		double HullMinX = CombinedBox.Min.X, HullMaxX = CombinedBox.Max.X;
		double HullMinY = CombinedBox.Min.Y, HullMaxY = CombinedBox.Max.Y;
		if (const FMeshDescription* CombinedDesc = CombinedMesh->GetMeshDescription(0))
		{
			FStaticMeshConstAttributes CombinedAttrs(*CombinedDesc);
			TVertexAttributesConstRef<FVector3f> CombinedVerts = CombinedAttrs.GetVertexPositions();
			TArray<FVector> VertPositions;
			VertPositions.Reserve(CombinedDesc->Vertices().Num());
			for (const FVertexID VertID : CombinedDesc->Vertices().GetElementIDs())
			{
				VertPositions.Add(FVector(CombinedVerts[VertID]));
			}
			if (FIntersectionConflictSolver::BuildWaistSliceConvexHull2D(VertPositions, BakedHull2D, BakedRadiusCm, 8, 2.5f))
			{
				HullMinX = DBL_MAX; HullMaxX = -DBL_MAX;
				HullMinY = DBL_MAX; HullMaxY = -DBL_MAX;
				for (const FVector2D& Pt : BakedHull2D)
				{
					HullMinX = FMath::Min(HullMinX, Pt.X);
					HullMaxX = FMath::Max(HullMaxX, Pt.X);
					HullMinY = FMath::Min(HullMinY, Pt.Y);
					HullMaxY = FMath::Max(HullMaxY, Pt.Y);
				}
			}
		}

		// 6b. 自动构建物理破坏/骨骼形变/脱落部件档案（底盘刚体宽度与长度对齐腰线凸包，避免后视镜撑宽 Chaos 刚体）
		FVehicleCrashProfile CrashProfile = BuildCitySampleCrashProfile(
			Spec.FolderName, DestructibleMesh, CombinedMesh, WheelMounts, Spec.MassKg);
		if (BakedHull2D.Num() >= 3)
		{
			const double HullHalfX = FMath::Max(80.0, (HullMaxX - HullMinX) * 0.5);
			const double HullHalfY = FMath::Max(55.0, (HullMaxY - HullMinY) * 0.5);
			const double HullCenterX = (HullMinX + HullMaxX) * 0.5;
			CrashProfile.ChassisBoxExtent.X = HullHalfX * 0.98;
			CrashProfile.ChassisBoxExtent.Y = HullHalfY * 0.97;
			CrashProfile.ChassisBoxCenterOffset.X = HullCenterX;
		}
		CrashProfile.ExteriorDestructibleMesh = ExteriorDestructibleMesh;
		CrashProfile.TransparentGlassMesh = TransparentGlassMesh;

		int32 DeformBoneCount = 0;
		if (DestructibleMesh)
		{
			const FReferenceSkeleton& RefSkel = DestructibleMesh->GetRefSkeleton();
			for (int32 i = 0; i < RefSkel.GetNum(); ++i)
			{
				if (FTrafficCrashDeformationSolver::IsDeformableBoneName(RefSkel.GetBoneName(i)))
				{
					++DeformBoneCount;
				}
			}
		}

		// 7. 创建或更新 /Game/TrafficSim/Vehicles/DA_MassTraffic_CS_*
		const FString DAPkgPath = FString::Printf(TEXT("%s/%s"), VehicleDataAssetDir, Spec.DataAssetName);
		const FString DAObjPath = FString::Printf(TEXT("%s.%s"), *DAPkgPath, Spec.DataAssetName);
		UPackage* DAPkg = CreatePackage(*DAPkgPath);
		DAPkg->FullyLoad();

		UMassEntityConfigAsset* VehConfig = FindObject<UMassEntityConfigAsset>(DAPkg, Spec.DataAssetName);
		if (!VehConfig && FPackageName::DoesPackageExist(DAPkgPath))
		{
			VehConfig = LoadObject<UMassEntityConfigAsset>(nullptr, *DAObjPath);
		}
		if (!VehConfig)
		{
			VehConfig = NewObject<UMassEntityConfigAsset>(DAPkg, FName(Spec.DataAssetName), RF_Public | RF_Standalone);
		}

		FMassEntityConfig& MutableCfg = VehConfig->GetMutableConfig();
		MutableCfg.SetParentAsset(*ParentEntityConfig);

		if (LegacyTemplateCar)
		{
			for (const UMassEntityTraitBase* TemplateTrait : LegacyTemplateCar->GetConfig().GetTraits())
			{
				if (!TemplateTrait
					|| TemplateTrait->IsA<UMassVisualizationTrait>()
					|| TemplateTrait->IsA<UVehicleKinematicsTrait>())
				{
					continue;
				}
				if (!MutableCfg.FindTrait(TemplateTrait->GetClass()))
				{
					if (UMassEntityTraitBase* ClonedTrait = DuplicateObject<UMassEntityTraitBase>(TemplateTrait, VehConfig))
					{
						MutableCfg.AddTrait(*ClonedTrait);
					}
				}
			}
		}

		UMassVisualizationTrait* VisTrait = const_cast<UMassVisualizationTrait*>(
			Cast<UMassVisualizationTrait>(MutableCfg.FindTrait(UMassVisualizationTrait::StaticClass())));
		if (!VisTrait)
		{
			VisTrait = NewObject<UMassMovableVisualizationTrait>(VehConfig);
			MutableCfg.AddTrait(*VisTrait);
		}

		VisTrait->StaticMeshInstanceDesc.bUseTransformOffset = false;
		VisTrait->StaticMeshInstanceDesc.TransformOffset = FTransform::Identity;
		VisTrait->StaticMeshInstanceDesc.Meshes.Reset(3);

		FMassStaticMeshInstanceVisualizationMeshDesc& NearBodyDesc = VisTrait->StaticMeshInstanceDesc.Meshes.AddDefaulted_GetRef();
		NearBodyDesc.Mesh = NoWheelMesh;
		NearBodyDesc.MinLODSignificance = 0.0f;
		NearBodyDesc.MaxLODSignificance = 1.0f;
		NearBodyDesc.bCastShadows = true;
		NearBodyDesc.Mobility = EComponentMobility::Movable;
		NearBodyDesc.ISMComponentClass = UInstancedStaticMeshComponent::StaticClass();

		FMassStaticMeshInstanceVisualizationMeshDesc& FarCombinedDesc = VisTrait->StaticMeshInstanceDesc.Meshes.AddDefaulted_GetRef();
		FarCombinedDesc.Mesh = CombinedMesh;
		FarCombinedDesc.MinLODSignificance = 1.0f;
		FarCombinedDesc.MaxLODSignificance = 4.0f;
		FarCombinedDesc.bCastShadows = true;
		FarCombinedDesc.Mobility = EComponentMobility::Movable;
		FarCombinedDesc.ISMComponentClass = UInstancedStaticMeshComponent::StaticClass();

		FMassStaticMeshInstanceVisualizationMeshDesc& GlassTransDesc = VisTrait->StaticMeshInstanceDesc.Meshes.AddDefaulted_GetRef();
		GlassTransDesc.Mesh = TransparentGlassMesh;
		GlassTransDesc.MinLODSignificance = 0.0f;
		GlassTransDesc.MaxLODSignificance = 4.0f;
		GlassTransDesc.bCastShadows = false;
		GlassTransDesc.Mobility = EComponentMobility::Movable;
		GlassTransDesc.ISMComponentClass = UInstancedStaticMeshComponent::StaticClass();

		VisTrait->Params.LODRepresentation[EMassLOD::High] = EMassRepresentationType::StaticMeshInstance;
		VisTrait->Params.LODRepresentation[EMassLOD::Medium] = EMassRepresentationType::StaticMeshInstance;
		VisTrait->Params.LODRepresentation[EMassLOD::Low] = EMassRepresentationType::StaticMeshInstance;
		VisTrait->Params.LODRepresentation[EMassLOD::Off] = EMassRepresentationType::None;

		VisTrait->LODParams.BaseLODDistance[EMassLOD::High] = 0.0f;
		VisTrait->LODParams.BaseLODDistance[EMassLOD::Medium] = 4500.0f;
		VisTrait->LODParams.BaseLODDistance[EMassLOD::Low] = 11000.0f;
		VisTrait->LODParams.BaseLODDistance[EMassLOD::Off] = 35000.0f;

		VisTrait->LODParams.VisibleLODDistance[EMassLOD::High] = 0.0f;
		VisTrait->LODParams.VisibleLODDistance[EMassLOD::Medium] = 5500.0f;
		VisTrait->LODParams.VisibleLODDistance[EMassLOD::Low] = 13000.0f;
		VisTrait->LODParams.VisibleLODDistance[EMassLOD::Off] = 40000.0f;

		VisTrait->LODParams.LODMaxCount[EMassLOD::High] = 128;
		VisTrait->LODParams.LODMaxCount[EMassLOD::Medium] = 256;
		VisTrait->LODParams.LODMaxCount[EMassLOD::Low] = 512;
		VisTrait->LODParams.LODMaxCount[EMassLOD::Off] = MAX_int32;
		// 必须绑定 FMassCrowdTag::StaticStruct()，否则 UMassCrowdVisualizationLODProcessor 会跳过 PrepareExecution(Viewers) 导致车辆全员 Off 隐形
		VisTrait->LODParams.FilterTag = FMassCrowdTag::StaticStruct();

		UVehicleKinematicsTrait* KinTrait = const_cast<UVehicleKinematicsTrait*>(
			Cast<UVehicleKinematicsTrait>(MutableCfg.FindTrait(UVehicleKinematicsTrait::StaticClass())));
		if (!KinTrait)
		{
			KinTrait = NewObject<UVehicleKinematicsTrait>(VehConfig);
			MutableCfg.AddTrait(*KinTrait);
		}
		KinTrait->WheelMesh = CenteredWheelMesh;
		KinTrait->WheelMounts = WheelMounts;
		KinTrait->BaseWheelRadiusCm = WheelRadiusCm;
		KinTrait->BaseWheelWidthCm = WheelWidthCm;
		KinTrait->WheelRadiusCm = WheelRadiusCm;
		KinTrait->MaxSteerAngleDeg = Spec.MaxSteerDeg;
		KinTrait->SuspensionPivotZCm = WheelRadiusCm * 1.2f;
		KinTrait->WheelMaxLODSignificance = 1.0f;
		KinTrait->bCastWheelShadows = true;
		KinTrait->bEnableBodySuspension = true;
		KinTrait->CrashProfile = CrashProfile;
		KinTrait->CollisionHull2D = BakedHull2D;
		KinTrait->CollisionBoundingRadiusCm = BakedRadiusCm;

		VehConfig->MarkPackageDirty();
		FAssetRegistryModule::AssetCreated(VehConfig);
		if (!SaveAssetPackage(VehConfig, ErrorMsg))
		{
			UE_LOG(LogVehicleKinematicsSetup, Error, TEXT("保存 CitySample 车型 DA 失败 [%s]: %s"), Spec.DataAssetName, *ErrorMsg);
			return 1;
		}

		FMassSpawnedEntityType& Entry = CitySampleFleet.AddDefaulted_GetRef();
		Entry.EntityConfig = VehConfig;
		Entry.Proportion = Spec.SpawnProportion;

		UE_LOG(LogVehicleKinematicsSetup, Log,
			TEXT("[CITYSAMPLE OK] %-18s | Raw(L=%.0f W=%.0f) -> Hull2D[%d](X=[%.0f,%.0f] W=%.0f R=%.0f) | 测轮=%s (%.1f, %.1f, R=%.1f) | 形变骨=%2d | 脱落件=%2d | 补轮=%d"),
			Spec.FolderName,
			CombinedSize.X, CombinedSize.Y,
			BakedHull2D.Num(), HullMinX, HullMaxX, (HullMaxY - HullMinY), BakedRadiusCm,
			*WheelMeasureStrategy,
			WheelMounts[0].LocalOffset.X,
			WheelMounts[2].LocalOffset.X,
			WheelRadiusCm,
			DeformBoneCount,
			CrashProfile.DetachableParts.Num(),
			CrashProfile.bAttachFallbackWheels ? 1 : 0);
	}

	UTrafficSimulationConfig* TrafficConfig = LoadObject<UTrafficSimulationConfig>(nullptr, DefaultTrafficConfigPath);
	if (!TrafficConfig)
	{
		UE_LOG(LogVehicleKinematicsSetup, Error, TEXT("无法加载默认交通配置 %s"), DefaultTrafficConfigPath);
		return 1;
	}

	TrafficConfig->VehicleTypes = MoveTemp(CitySampleFleet);
	TrafficConfig->bAutoCalibrateVehicleLengthFromMeshBounds = true;
	TrafficConfig->MarkPackageDirty();
	if (!SaveAssetPackage(TrafficConfig, ErrorMsg))
	{
		UE_LOG(LogVehicleKinematicsSetup, Error, TEXT("保存 DA_TrafficConfig 失败: %s"), *ErrorMsg);
		return 1;
	}

	UE_LOG(LogVehicleKinematicsSetup, Log,
		TEXT("=== SetupCitySampleVehicles 完成：6 款 CitySample 载具已接入 DA_TrafficConfig (%d 项) ==="),
		TrafficConfig->VehicleTypes.Num());
	return 0;
}
#endif // WITH_EDITOR
