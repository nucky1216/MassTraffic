#include "RoadProceduralGen/RoadProceduralAssetsBuilderCommandlet.h"

URoadProceduralAssetsBuilderCommandlet::URoadProceduralAssetsBuilderCommandlet()
{
	IsClient = false;
	IsServer = false;
	IsEditor = true;
	LogToConsole = true;
}

#if WITH_EDITOR

#include "AssetRegistry/AssetRegistryModule.h"
#include "Engine/Blueprint.h"
#include "Engine/StaticMesh.h"
#include "Engine/Texture2D.h"
#include "Factories/MaterialFactoryNew.h"
#include "Factories/MaterialInstanceConstantFactoryNew.h"
#include "HAL/FileManager.h"
#include "Kismet2/BlueprintEditorUtils.h"
#include "Kismet2/KismetEditorUtilities.h"
#include "Materials/Material.h"
#include "Materials/MaterialInterface.h"
#include "Materials/MaterialInstance.h"
#include "Materials/MaterialExpressionAppendVector.h"
#include "Materials/MaterialExpressionComponentMask.h"
#include "Materials/MaterialExpressionConstant.h"
#include "Materials/MaterialExpressionConstant3Vector.h"
#include "Materials/MaterialExpressionCustom.h"
#include "Materials/MaterialExpressionMultiply.h"
#include "Materials/MaterialExpressionScalarParameter.h"
#include "Materials/MaterialExpressionTextureCoordinate.h"
#include "Materials/MaterialExpressionTextureSampleParameter2D.h"
#include "Materials/MaterialExpressionTime.h"
#include "Materials/MaterialExpressionTransformPosition.h"
#include "Materials/MaterialExpressionWorldPosition.h"
#include "Materials/MaterialInstanceConstant.h"
#include "Misc/CommandLine.h"
#include "Misc/PackageName.h"
#include "Misc/Paths.h"
#include "RoadProceduralGen/RoadMarkingCPDDriver.h"
#include "RoadProceduralGen/RoadProceduralGenTypes.h"
#include "RoadProceduralGen/RoadProceduralGeneratorActor.h"
#include "RoadProceduralGen/RoadProceduralStyleDataAsset.h"
#include "ShaderCompiler.h"
#include "StaticMeshResources.h"
#include "UObject/Package.h"
#include "UObject/SavePackage.h"

namespace
{
	constexpr const TCHAR* RoadProceduralBasePath = TEXT("/Game/Blender2UE/RoadProcedural");
	constexpr const TCHAR* RoadProceduralMatPath = TEXT("/Game/Blender2UE/RoadProcedural/Materials");

	template <typename TAsset>
	TAsset* LoadRequiredAsset(const TCHAR* AssetObjectPath, TArray<FString>& OutErrors)
	{
		TAsset* Loaded = LoadObject<TAsset>(nullptr, AssetObjectPath);
		if (!Loaded)
		{
			OutErrors.Add(FString::Printf(TEXT("缺少已入库资产: %s"), AssetObjectPath));
		}
		return Loaded;
	}

	bool SaveGeneratedPackage(UObject* Asset, FString& OutError)
	{
		if (!Asset)
		{
			OutError = TEXT("SaveGeneratedPackage: Asset 为空");
			return false;
		}
		UPackage* Pkg = Asset->GetOutermost();
		if (!Pkg)
		{
			OutError = FString::Printf(TEXT("SaveGeneratedPackage: 无法找到 Package (%s)"), *Asset->GetName());
			return false;
		}

		FString PackageFilename;
		if (!FPackageName::TryConvertLongPackageNameToFilename(
			Pkg->GetName(),
			PackageFilename,
			FPackageName::GetAssetPackageExtension()))
		{
			OutError = FString::Printf(TEXT("无法转换包名至磁盘路径: %s"), *Pkg->GetName());
			return false;
		}

		IFileManager::Get().MakeDirectory(*FPaths::GetPath(PackageFilename), true);

		FSavePackageArgs SaveArgs;
		SaveArgs.TopLevelFlags = RF_Public | RF_Standalone;
		SaveArgs.SaveFlags = SAVE_NoError;
		SaveArgs.bWarnOfLongFilename = false;
		SaveArgs.bSlowTask = false;

		if (!UPackage::SavePackage(Pkg, Asset, *PackageFilename, SaveArgs))
		{
			OutError = FString::Printf(TEXT("SavePackage 失败: %s -> %s"), *Pkg->GetName(), *PackageFilename);
			return false;
		}

		UE_LOG(LogRoadProceduralGen, Log, TEXT("[SAVED] %s -> %s"), *Pkg->GetName(), *PackageFilename);
		return true;
	}

	template <typename TExpr>
	TExpr* AddMatExpr(UMaterial* Material, int32 PosX, int32 PosY)
	{
		TExpr* Expr = NewObject<TExpr>(Material);
		Expr->MaterialExpressionEditorX = PosX;
		Expr->MaterialExpressionEditorY = PosY;
		Material->GetExpressionCollection().AddExpression(Expr);
		return Expr;
	}

	UMaterialExpressionScalarParameter* AddCPDScalar(
		UMaterial* Material,
		const TCHAR* ParamName,
		uint8 PrimitiveIndex,
		float DefaultVal,
		int32 PosX,
		int32 PosY)
	{
		UMaterialExpressionScalarParameter* Param = AddMatExpr<UMaterialExpressionScalarParameter>(Material, PosX, PosY);
		Param->ParameterName = ParamName;
		Param->Group = TEXT("CPD_RoadSlots");
		Param->DefaultValue = DefaultVal;
		Param->bUseCustomPrimitiveData = true;
		Param->PrimitiveDataIndex = PrimitiveIndex;
		return Param;
	}

	UMaterialExpressionAppendVector* PackFourScalars(
		UMaterial* Material,
		UMaterialExpression* S0,
		UMaterialExpression* S1,
		UMaterialExpression* S2,
		UMaterialExpression* S3,
		int32 PosX,
		int32 PosY)
	{
		UMaterialExpressionAppendVector* App01 = AddMatExpr<UMaterialExpressionAppendVector>(Material, PosX, PosY);
		App01->A.Connect(0, S0);
		App01->B.Connect(0, S1);

		UMaterialExpressionAppendVector* App23 = AddMatExpr<UMaterialExpressionAppendVector>(Material, PosX, PosY + 80);
		App23->A.Connect(0, S2);
		App23->B.Connect(0, S3);

		UMaterialExpressionAppendVector* App0123 = AddMatExpr<UMaterialExpressionAppendVector>(Material, PosX + 180, PosY + 40);
		App0123->A.Connect(0, App01);
		App0123->B.Connect(0, App23);
		return App0123;
	}

	void RebuildCustomOutputsLocal(UMaterialExpressionCustom* CustomNode)
	{
		CustomNode->Outputs.Reset(CustomNode->AdditionalOutputs.Num() + 1);
		if (CustomNode->AdditionalOutputs.Num() == 0)
		{
			CustomNode->bShowOutputNameOnPin = false;
			CustomNode->Outputs.Add(FExpressionOutput(TEXT("")));
		}
		else
		{
			CustomNode->bShowOutputNameOnPin = true;
			CustomNode->Outputs.Add(FExpressionOutput(TEXT("return")));
			for (const FCustomOutput& CustomOutput : CustomNode->AdditionalOutputs)
			{
				if (!CustomOutput.OutputName.IsNone())
				{
					CustomNode->Outputs.Add(FExpressionOutput(CustomOutput.OutputName));
				}
			}
		}
	}

	UMaterial* CreateOrResetMaterialAsset(const FString& PackageDir, const FString& AssetName)
	{
		const FString PackagePath = FString::Printf(TEXT("%s/%s"), *PackageDir, *AssetName);
		UPackage* Pkg = CreatePackage(*PackagePath);
		Pkg->FullyLoad();

		UMaterialFactoryNew* Factory = NewObject<UMaterialFactoryNew>();
		UMaterial* Mat = Cast<UMaterial>(Factory->FactoryCreateNew(
			UMaterial::StaticClass(),
			Pkg,
			FName(*AssetName),
			RF_Public | RF_Standalone,
			nullptr,
			GWarn));

		UMaterialEditorOnlyData* EditorData = Mat->GetEditorOnlyData();
		EditorData->ExpressionCollection.Expressions.Empty();
		EditorData->BaseColor.Expression = nullptr;
		EditorData->Metallic.Expression = nullptr;
		EditorData->Specular.Expression = nullptr;
		EditorData->Roughness.Expression = nullptr;
		EditorData->Normal.Expression = nullptr;
		EditorData->EmissiveColor.Expression = nullptr;
		EditorData->OpacityMask.Expression = nullptr;

		Mat->MaterialDomain = MD_Surface;
		Mat->BlendMode = BLEND_Opaque;
		Mat->SetShadingModel(MSM_DefaultLit);
		Mat->bTangentSpaceNormal = true;
		return Mat;
	}

	void ResetExistingMaterialGraph(UMaterial* Mat)
	{
		UMaterialEditorOnlyData* EditorData = Mat->GetEditorOnlyData();
		EditorData->ExpressionCollection.Expressions.Empty();
		EditorData->BaseColor.Expression = nullptr;
		EditorData->Metallic.Expression = nullptr;
		EditorData->Specular.Expression = nullptr;
		EditorData->Roughness.Expression = nullptr;
		EditorData->Normal.Expression = nullptr;
		EditorData->EmissiveColor.Expression = nullptr;
		EditorData->OpacityMask.Expression = nullptr;
		Mat->MaterialDomain = MD_Surface;
		Mat->BlendMode = BLEND_Opaque;
		Mat->SetShadingModel(MSM_DefaultLit);
		Mat->bTangentSpaceNormal = true;
	}

	bool CompileAndSaveMaterial(UMaterial* Mat, FString& OutError)
	{
		Mat->PreEditChange(nullptr);
		Mat->PostEditChange();

		if (FMaterialResource* MatRes = Mat->GetMaterialResource(GMaxRHIFeatureLevel))
		{
			const TArray<FString>& CompileErrors = MatRes->GetCompileErrors();
			if (CompileErrors.Num() > 0)
			{
				OutError = FString::Printf(TEXT("材质 %s 编译失败: %s"), *Mat->GetName(), *FString::Join(CompileErrors, TEXT(" | ")));
				return false;
			}
		}

		Mat->MarkPackageDirty();
		FAssetRegistryModule::AssetCreated(Mat);
		return SaveGeneratedPackage(Mat, OutError);
	}

	UMaterial* BuildAsphaltSDFMasterMaterial(UTexture2D* MicroDetailTex, const bool bInvertV, FString& OutError)
	{
		UMaterial* Mat = CreateOrResetMaterialAsset(RoadProceduralMatPath, TEXT("M_Road_Asphalt_Param"));
		Mat->bUsedWithSplineMeshes = true;
		Mat->bUsedWithStaticLighting = true;

		// CPD[0..15]
		auto* S0 = AddCPDScalar(Mat, TEXT("CPD0_TotalWidthCm"), 0, 1400.0f, -1200, -500);
		auto* S1 = AddCPDScalar(Mat, TEXT("CPD1_SlotCount"), 1, 4.0f, -1200, -420);
		auto* S2 = AddCPDScalar(Mat, TEXT("CPD2_DividerVMin"), 2, 0.5f, -1200, -340);
		auto* S3 = AddCPDScalar(Mat, TEXT("CPD3_DividerVMax"), 3, 0.5f, -1200, -260);
		auto* CPD0_3 = PackFourScalars(Mat, S0, S1, S2, S3, -950, -450);

		auto* S4 = AddCPDScalar(Mat, TEXT("CPD4_StartStopVMin"), 4, -1.0f, -1200, -140);
		auto* S5 = AddCPDScalar(Mat, TEXT("CPD5_StartStopVMax"), 5, -1.0f, -1200, -60);
		auto* S6 = AddCPDScalar(Mat, TEXT("CPD6_EndStopVMin"), 6, -1.0f, -1200, 20);
		auto* S7 = AddCPDScalar(Mat, TEXT("CPD7_EndStopVMax"), 7, -1.0f, -1200, 100);
		auto* CPD4_7 = PackFourScalars(Mat, S4, S5, S6, S7, -950, -90);

		auto* S8 = AddCPDScalar(Mat, TEXT("CPD8_SegmentLengthM"), 8, 40.0f, -1200, 220);
		auto* S9 = AddCPDScalar(Mat, TEXT("CPD9_SolidLaneBits"), 9, 0.0f, -1200, 300);
		auto* S10 = AddCPDScalar(Mat, TEXT("CPD10_BusLaneBits"), 10, 0.0f, -1200, 380);
		auto* S11 = AddCPDScalar(Mat, TEXT("CPD11_DraftHighlightAlpha"), 11, 0.0f, -1200, 460);
		auto* CPD8_11 = PackFourScalars(Mat, S8, S9, S10, S11, -950, 270);

		auto* S12 = AddCPDScalar(Mat, TEXT("CPD12_WaitHeatmap"), 12, 0.0f, -1200, 580);
		auto* S13 = AddCPDScalar(Mat, TEXT("CPD13_VariableLaneBits"), 13, 0.0f, -1200, 660);
		auto* S14 = AddCPDScalar(Mat, TEXT("CPD14_ChunkStartArcM"), 14, 0.0f, -1200, 740);
		auto* S15 = AddCPDScalar(Mat, TEXT("CPD15_ChunkLengthM"), 15, 4.0f, -1200, 820);
		auto* CPD12_15 = PackFourScalars(Mat, S12, S13, S14, S15, -950, 630);

		auto* InvertVParam = AddMatExpr<UMaterialExpressionScalarParameter>(Mat, -950, 920);
		InvertVParam->ParameterName = TEXT("InvertV");
		InvertVParam->Group = TEXT("RoadLayout");
		InvertVParam->DefaultValue = bInvertV ? 1.0f : 0.0f;

		auto* ApproachLenParam = AddMatExpr<UMaterialExpressionScalarParameter>(Mat, -950, 1000);
		ApproachLenParam->ParameterName = TEXT("SolidApproachLengthM");
		ApproachLenParam->Group = TEXT("RoadLayout");
		ApproachLenParam->DefaultValue = 20.0f;

		auto* SetbackParam = AddMatExpr<UMaterialExpressionScalarParameter>(Mat, -950, 1080);
		SetbackParam->ParameterName = TEXT("StopLineSetbackM");
		SetbackParam->Group = TEXT("RoadLayout");
		SetbackParam->DefaultValue = 3.5f;

		auto* SurfaceTypeParam = AddMatExpr<UMaterialExpressionScalarParameter>(Mat, -950, 1160);
		SurfaceTypeParam->ParameterName = TEXT("SurfaceType");
		SurfaceTypeParam->Group = TEXT("RoadSurface");
		SurfaceTypeParam->DefaultValue = 0.0f; // 0=写实沥青, 1=写实水泥混凝土

		auto* RoadLayoutVec = PackFourScalars(Mat, InvertVParam, ApproachLenParam, SetbackParam, SurfaceTypeParam, -720, 960);

		auto* TexCoord = AddMatExpr<UMaterialExpressionTextureCoordinate>(Mat, -950, -640);
		TexCoord->CoordinateIndex = 0;

		auto* WorldPos = AddMatExpr<UMaterialExpressionWorldPosition>(Mat, -1350, -840);
		auto* WorldPosXY = AddMatExpr<UMaterialExpressionComponentMask>(Mat, -1180, -840);
		WorldPosXY->R = true;
		WorldPosXY->G = true;
		WorldPosXY->B = false;
		WorldPosXY->A = false;
		WorldPosXY->Input.Connect(0, WorldPos);

		auto* TileScale = AddMatExpr<UMaterialExpressionConstant>(Mat, -1180, -760);
		TileScale->R = 0.0025f;
		auto* MicroUVMul = AddMatExpr<UMaterialExpressionMultiply>(Mat, -980, -800);
		MicroUVMul->A.Connect(0, WorldPosXY);
		MicroUVMul->B.Connect(0, TileScale);

		auto* MicroSample = AddMatExpr<UMaterialExpressionTextureSampleParameter2D>(Mat, -720, -820);
		MicroSample->ParameterName = TEXT("AsphaltMicroDetail");
		MicroSample->Group = TEXT("Textures");
		MicroSample->Texture = MicroDetailTex;
		MicroSample->SamplerType = UMaterialExpressionTextureBase::GetSamplerTypeForTexture(MicroDetailTex);
		MicroSample->Coordinates.Connect(0, MicroUVMul);

		// 可选接入 CitySample Megascans 写实沥青 PBR 贴图（Albedo + Normal + AOMRD），按 2.2m 真实尺度世界坐标平铺
		UTexture2D* AsphaltAlbedoTex = LoadObject<UTexture2D>(nullptr, TEXT("/Game/Megascans/Surfaces/Asphalt_Dried01_2x2/Asphalt_Dried01_C.Asphalt_Dried01_C"));
		UTexture2D* AsphaltNormalTex = LoadObject<UTexture2D>(nullptr, TEXT("/Game/Megascans/Surfaces/Asphalt_Dried01_2x2/Asphalt_Dried01_N.Asphalt_Dried01_N"));
		UTexture2D* AsphaltAOMRDTex = LoadObject<UTexture2D>(nullptr, TEXT("/Game/Megascans/Surfaces/Asphalt_Dried01_2x2/Asphalt_Dried01_AOMRD.Asphalt_Dried01_AOMRD"));
		const bool bHasMegascansAsphalt = (AsphaltAlbedoTex != nullptr && AsphaltNormalTex != nullptr && AsphaltAOMRDTex != nullptr);

		auto* PBRTileScale = AddMatExpr<UMaterialExpressionScalarParameter>(Mat, -1180, -1080);
		PBRTileScale->ParameterName = TEXT("AsphaltPBRTileScale");
		PBRTileScale->Group = TEXT("RoadSurface");
		PBRTileScale->DefaultValue = 0.0045f; // ~2.22m 平铺，匹配 Megascans 2x2m 实拍沥青尺度

		auto* PBRUVMul = AddMatExpr<UMaterialExpressionMultiply>(Mat, -980, -1080);
		PBRUVMul->A.Connect(0, WorldPosXY);
		PBRUVMul->B.Connect(0, PBRTileScale);

		auto* UsePBRParam = AddMatExpr<UMaterialExpressionScalarParameter>(Mat, -950, 1240);
		UsePBRParam->ParameterName = TEXT("UsePBRAsphalt");
		UsePBRParam->Group = TEXT("RoadSurface");
		UsePBRParam->DefaultValue = bHasMegascansAsphalt ? 1.0f : 0.0f;

		UMaterialExpression* AsphaltAlbedoExpr = MicroSample;
		UMaterialExpression* AsphaltNormalExpr = nullptr;
		UMaterialExpression* AsphaltAORMExpr = MicroSample;
		if (bHasMegascansAsphalt)
		{
			auto* AlbedoSample = AddMatExpr<UMaterialExpressionTextureSampleParameter2D>(Mat, -720, -1240);
			AlbedoSample->ParameterName = TEXT("AsphaltAlbedo");
			AlbedoSample->Group = TEXT("Textures");
			AlbedoSample->Texture = AsphaltAlbedoTex;
			AlbedoSample->SamplerType = UMaterialExpressionTextureBase::GetSamplerTypeForTexture(AsphaltAlbedoTex);
			AlbedoSample->Coordinates.Connect(0, PBRUVMul);
			AsphaltAlbedoExpr = AlbedoSample;

			auto* NormalSample = AddMatExpr<UMaterialExpressionTextureSampleParameter2D>(Mat, -720, -1080);
			NormalSample->ParameterName = TEXT("AsphaltNormal");
			NormalSample->Group = TEXT("Textures");
			NormalSample->Texture = AsphaltNormalTex;
			NormalSample->SamplerType = UMaterialExpressionTextureBase::GetSamplerTypeForTexture(AsphaltNormalTex);
			NormalSample->Coordinates.Connect(0, PBRUVMul);
			AsphaltNormalExpr = NormalSample;

			auto* AORMSample = AddMatExpr<UMaterialExpressionTextureSampleParameter2D>(Mat, -720, -940);
			AORMSample->ParameterName = TEXT("AsphaltAOMRD");
			AORMSample->Group = TEXT("Textures");
			AORMSample->Texture = AsphaltAOMRDTex;
			AORMSample->SamplerType = UMaterialExpressionTextureBase::GetSamplerTypeForTexture(AsphaltAOMRDTex);
			AORMSample->Coordinates.Connect(0, PBRUVMul);
			AsphaltAORMExpr = AORMSample;
		}
		else
		{
			auto* FlatNormal = AddMatExpr<UMaterialExpressionConstant3Vector>(Mat, -720, -1020);
			FlatNormal->Constant = FLinearColor(0.0f, 0.0f, 1.0f);
			AsphaltNormalExpr = FlatNormal;
		}

		auto* TimeNode = AddMatExpr<UMaterialExpressionTime>(Mat, -720, 1200);

		UMaterialExpressionCustom* CustomNode = AddMatExpr<UMaterialExpressionCustom>(Mat, -320, -40);
		CustomNode->Description = TEXT("RoadSDF_RealisticSurface_WithAA");
		CustomNode->OutputType = CMOT_Float3;

		FCustomOutput& RoughOut = CustomNode->AdditionalOutputs.AddDefaulted_GetRef();
		RoughOut.OutputName = TEXT("OutRoughness");
		RoughOut.OutputType = CMOT_Float1;

		FCustomOutput& NormalOut = CustomNode->AdditionalOutputs.AddDefaulted_GetRef();
		NormalOut.OutputName = TEXT("OutNormal");
		NormalOut.OutputType = CMOT_Float3;

		FCustomOutput& EmissiveOut = CustomNode->AdditionalOutputs.AddDefaulted_GetRef();
		EmissiveOut.OutputName = TEXT("OutEmissive");
		EmissiveOut.OutputType = CMOT_Float3;
		RebuildCustomOutputsLocal(CustomNode);

		auto AddCustomInput = [CustomNode](const TCHAR* Name, UMaterialExpression* SrcExpr, int32 OutIdx = 0)
		{
			FCustomInput& In = CustomNode->Inputs.AddDefaulted_GetRef();
			In.InputName = Name;
			In.Input.Connect(OutIdx, SrcExpr);
		};

		AddCustomInput(TEXT("UV"), TexCoord);
		AddCustomInput(TEXT("CPD0_3"), CPD0_3);
		AddCustomInput(TEXT("CPD4_7"), CPD4_7);
		AddCustomInput(TEXT("CPD8_11"), CPD8_11);
		AddCustomInput(TEXT("CPD12_15"), CPD12_15);
		AddCustomInput(TEXT("LayoutCfg"), RoadLayoutVec);
		AddCustomInput(TEXT("MicroSample"), MicroSample);
		AddCustomInput(TEXT("WorldXY"), WorldPosXY);
		AddCustomInput(TEXT("TimeSec"), TimeNode);
		AddCustomInput(TEXT("AsphaltAlbedo"), AsphaltAlbedoExpr);
		AddCustomInput(TEXT("AsphaltNormal"), AsphaltNormalExpr);
		AddCustomInput(TEXT("AsphaltAORM"), AsphaltAORMExpr);
		AddCustomInput(TEXT("UsePBRAsphalt"), UsePBRParam);

		CustomNode->Code = TEXT(
			"float totalWidthCm = max(CPD0_3.x, 100.0);\n"
			"int slotCount = max(1, (int)round(CPD0_3.y));\n"
			"float divVMin = CPD0_3.z;\n"
			"float divVMax = CPD0_3.w;\n"
			"float startStopVMin = CPD4_7.x;\n"
			"float startStopVMax = CPD4_7.y;\n"
			"float endStopVMin = CPD4_7.z;\n"
			"float endStopVMax = CPD4_7.w;\n"
			"float segLenM = max(CPD8_11.x, 1.0);\n"
			"int busBits = (int)round(CPD8_11.z);\n"
			"float highlightMode = max(CPD8_11.w, 0.0);\n"
			"float heatmap = saturate(CPD12_15.x);\n"
			"float chunkStartArcM = CPD12_15.z;\n"
			"float chunkLenM = max(CPD12_15.w, 0.01);\n"
			"float invertV = LayoutCfg.x;\n"
			"float approachLenM = max(LayoutCfg.y, 1.0);\n"
			"float stopSetbackM = max(LayoutCfg.z, 0.5);\n"
			"float surfaceType = LayoutCfg.w;\n"
			"\n"
			"float v = lerp(UV.y, 1.0 - UV.y, invertV);\n"
			"float yCm = v * totalWidthCm;\n"
			"float arcM = chunkStartArcM + UV.x * chunkLenM;\n"
			"float arcCm = arcM * 100.0;\n"
			"float fwY = max(fwidth(yCm), 0.25);\n"
			"float fwArc = max(fwidth(arcM), 0.01);\n"
			"\n"
			"// 多频程序化骨料 / 老化斑驳 / 细粒度微高度场\n"
			"float microTex = dot(MicroSample.rgb, float3(0.333, 0.333, 0.334));\n"
			"float2 pFine = WorldXY * 0.22;\n"
			"float2 iFine = floor(pFine); float2 fFine = frac(pFine); float2 uFine = fFine * fFine * (3.0 - 2.0 * fFine);\n"
			"float nFine = lerp(lerp(frac(sin(dot(iFine + float2(0,0), float2(127.1, 311.7))) * 43758.5453), frac(sin(dot(iFine + float2(1,0), float2(127.1, 311.7))) * 43758.5453), uFine.x),\n"
			"                   lerp(frac(sin(dot(iFine + float2(0,1), float2(127.1, 311.7))) * 43758.5453), frac(sin(dot(iFine + float2(1,1), float2(127.1, 311.7))) * 43758.5453), uFine.x), uFine.y);\n"
			"float2 pMid = WorldXY * 0.028;\n"
			"float2 iMid = floor(pMid); float2 fMid = frac(pMid); float2 uMid = fMid * fMid * (3.0 - 2.0 * fMid);\n"
			"float nMid = lerp(lerp(frac(sin(dot(iMid + float2(0,0), float2(269.5, 183.3))) * 43758.5453), frac(sin(dot(iMid + float2(1,0), float2(269.5, 183.3))) * 43758.5453), uMid.x),\n"
			"                  lerp(frac(sin(dot(iMid + float2(0,1), float2(269.5, 183.3))) * 43758.5453), frac(sin(dot(iMid + float2(1,1), float2(269.5, 183.3))) * 43758.5453), uMid.x), uMid.y);\n"
			"float2 pMacro = WorldXY * 0.0022;\n"
			"float2 iMacro = floor(pMacro); float2 fMacro = frac(pMacro); float2 uMacro = fMacro * fMacro * (3.0 - 2.0 * fMacro);\n"
			"float nMacro = lerp(lerp(frac(sin(dot(iMacro + float2(0,0), float2(419.2, 371.9))) * 43758.5453), frac(sin(dot(iMacro + float2(1,0), float2(419.2, 371.9))) * 43758.5453), uMacro.x),\n"
			"                    lerp(frac(sin(dot(iMacro + float2(0,1), float2(419.2, 371.9))) * 43758.5453), frac(sin(dot(iMacro + float2(1,1), float2(419.2, 371.9))) * 43758.5453), uMacro.x), uMacro.y);\n"
			"// 碎石高频闪点与修补深浅色差\n"
			"float speckle = step(0.78, frac(sin(dot(floor(WorldXY * 0.65), float2(12.9898, 78.233))) * 43758.5453));\n"
			"float detailCombo = saturate(microTex * 0.45 + nFine * 0.35 + nMid * 0.20);\n"
			"\n"
			"// 车道内车辙压光轨迹（每条车道 0.25 与 0.75 宽度位置）\n"
			"float laneLocalV = frac(v * (float)slotCount);\n"
			"float rutL = exp(-pow((laneLocalV - 0.27) / 0.11, 2.0));\n"
			"float rutR = exp(-pow((laneLocalV - 0.73) / 0.11, 2.0));\n"
			"float tireWear = saturate(max(rutL, rutR));\n"
			"\n"
			"// 写实沥青基底（优先使用 CitySample Megascans 实拍 PBR 贴图，兼容程序化回退与轮胎磨光低粗糙度）\n"
			"float3 asphaltDark = float3(0.036, 0.039, 0.045);\n"
			"float3 asphaltLight = float3(0.088, 0.092, 0.102);\n"
			"float3 asphaltCol = lerp(asphaltDark, asphaltLight, detailCombo) * lerp(0.84, 1.15, nMacro);\n"
			"asphaltCol += float3(0.022, 0.021, 0.020) * speckle * (1.0 - tireWear * 0.6);\n"
			"asphaltCol = lerp(asphaltCol, asphaltCol * float3(0.76, 0.78, 0.82), tireWear * 0.55);\n"
			"float asphaltRough = lerp(0.92, 0.76, detailCombo) - tireWear * 0.18;\n"
			"float usePBR = saturate(UsePBRAsphalt);\n"
			"float3 pbrCol = AsphaltAlbedo * lerp(0.72, 1.08, saturate(AsphaltAORM.r)) * lerp(0.86, 1.12, nMacro) * 0.72;\n"
			"pbrCol = lerp(pbrCol, pbrCol * float3(0.76, 0.78, 0.82), tireWear * 0.50);\n"
			"float pbrRough = clamp(lerp(0.56, 0.94, saturate(AsphaltAORM.b)) - tireWear * 0.16, 0.42, 0.96);\n"
			"float3 pbrNorm = normalize(float3(AsphaltNormal.xy * 0.85, max(AsphaltNormal.z, 0.25)));\n"
			"asphaltCol = lerp(asphaltCol, pbrCol, usePBR);\n"
			"asphaltRough = lerp(asphaltRough, pbrRough, usePBR);\n"
			"\n"
			"// 写实水泥混凝土基底（4m x 车道宽 伸缩缝板块 + 拉毛肌理 + 车辙油痕）\n"
			"float jointX = abs(fmod(abs(arcCm), 400.0) - 200.0);\n"
			"float jointXDist = 200.0 - jointX;\n"
			"float jointYDist = min(laneLocalV, 1.0 - laneLocalV) * (totalWidthCm / (float)slotCount);\n"
			"float slabJointMask = max(1.0 - smoothstep(0.4, 1.8, jointXDist), 1.0 - smoothstep(0.4, 1.8, jointYDist));\n"
			"float brushStripe = sin(yCm * 1.4 + nFine * 2.5) * 0.5 + 0.5;\n"
			"float3 concreteBase = lerp(float3(0.32, 0.315, 0.30), float3(0.47, 0.46, 0.435), detailCombo * 0.7 + brushStripe * 0.3);\n"
			"concreteBase *= lerp(0.88, 1.08, nMacro);\n"
			"concreteBase = lerp(concreteBase, concreteBase * float3(0.82, 0.80, 0.76), tireWear * 0.42);\n"
			"concreteBase = lerp(concreteBase, float3(0.11, 0.11, 0.115), slabJointMask * 0.85);\n"
			"float concreteRough = lerp(0.88, 0.74, detailCombo) - tireWear * 0.12 + slabJointMask * 0.1;\n"
			"\n"
			"float useConcrete = saturate(surfaceType);\n"
			"float3 baseSurface = lerp(asphaltCol, concreteBase, useConcrete);\n"
			"float roughness = clamp(lerp(asphaltRough, concreteRough, useConcrete), 0.42, 0.96);\n"
			"float grainWear = lerp(detailCombo, saturate(AsphaltAORM.r * 0.55 + AsphaltAORM.b * 0.45), usePBR);\n"
			"float wearMask = lerp(0.80, 1.0, grainWear) * (1.0 - tireWear * 0.14);\n"
			"\n"
			"// 路面切线空间微法线（Megascans 实拍颗粒法线或程序化法线，混凝土保留伸缩缝凹槽）\n"
			"float heightVal = detailCombo * 0.65 + speckle * 0.35 - slabJointMask * useConcrete * 1.4;\n"
			"float2 dH = float2(ddx(heightVal), ddy(heightVal));\n"
			"float3 procNorm = normalize(float3(-dH.x * 0.45, -dH.y * 0.45, 1.0));\n"
			"float3 surfNormal = normalize(lerp(lerp(procNorm, pbrNorm, usePBR), procNorm, useConcrete));\n"
			"\n"
			"// 公交专用道砖红微染色\n"
			"int laneIdx = clamp((int)floor(v * slotCount), 0, 15);\n"
			"if (((busBits >> laneIdx) & 1) != 0)\n"
			"{\n"
			"    baseSurface = lerp(baseSurface, float3(0.28, 0.068, 0.055), 0.68);\n"
			"}\n"
			"\n"
			"// 白色路缘边线（距道路边缘 15cm，线宽 12cm）\n"
			"float edgeLeftD = abs(yCm - 15.0) - 6.0;\n"
			"float edgeRightD = abs(yCm - (totalWidthCm - 15.0)) - 6.0;\n"
			"float edgeMask = max(1.0 - smoothstep(-fwY, fwY, edgeLeftD), 1.0 - smoothstep(-fwY, fwY, edgeRightD));\n"
			"\n"
			"// 中央双黄线（单行道 divVMin < 0 自动隐藏）\n"
			"float yellowMask = 0.0;\n"
			"if (divVMin >= 0.0)\n"
			"{\n"
			"    float divCenterCm = 0.5 * (divVMin + divVMax) * totalWidthCm;\n"
			"    float divHalfSpanCm = max(11.0, 0.5 * (divVMax - divVMin) * totalWidthCm);\n"
			"    float yLineA = abs(yCm - (divCenterCm - divHalfSpanCm)) - 5.0;\n"
			"    float yLineB = abs(yCm - (divCenterCm + divHalfSpanCm)) - 5.0;\n"
			"    yellowMask = max(1.0 - smoothstep(-fwY, fwY, yLineA), 1.0 - smoothstep(-fwY, fwY, yLineB));\n"
			"}\n"
			"\n"
			"// 停止线（仅在对应路口进口半幅且存在路口接入时显示）\n"
			"float stopMask = 0.0;\n"
			"if (startStopVMin >= 0.0)\n"
			"{\n"
			"    float inV = smoothstep(startStopVMin - 0.002, startStopVMin + 0.002, v) * (1.0 - smoothstep(startStopVMax - 0.002, startStopVMax + 0.002, v));\n"
			"    float stopD = abs(arcM - stopSetbackM) - 0.20;\n"
			"    stopMask = max(stopMask, inV * (1.0 - smoothstep(-fwArc, fwArc, stopD)));\n"
			"}\n"
			"if (endStopVMin >= 0.0)\n"
			"{\n"
			"    float inV = smoothstep(endStopVMin - 0.002, endStopVMin + 0.002, v) * (1.0 - smoothstep(endStopVMax - 0.002, endStopVMax + 0.002, v));\n"
			"    float stopD = abs(arcM - (segLenM - stopSetbackM)) - 0.20;\n"
			"    stopMask = max(stopMask, inV * (1.0 - smoothstep(-fwArc, fwArc, stopD)));\n"
			"}\n"
			"\n"
			"// 同向车道分隔线（进口停止线前 approachLenM 为实线，其余为 4m 实 / 6m 空虚线）\n"
			"float dashPeriod = fmod(max(arcM, 0.0), 10.0);\n"
			"float dashPattern = (1.0 - smoothstep(-fwArc, fwArc, dashPeriod - 4.0)) * smoothstep(-fwArc, fwArc, dashPeriod);\n"
			"float nearStartSolid = (startStopVMin >= 0.0 && arcM >= stopSetbackM && arcM <= stopSetbackM + approachLenM) ? 1.0 : 0.0;\n"
			"float nearEndSolid = (endStopVMin >= 0.0 && arcM <= (segLenM - stopSetbackM) && arcM >= (segLenM - stopSetbackM - approachLenM)) ? 1.0 : 0.0;\n"
			"float laneDividerMask = 0.0;\n"
			"float divCenterNorm = 0.5 * (divVMin + divVMax);\n"
			"for (int k = 1; k < 12; ++k)\n"
			"{\n"
			"    if (k >= slotCount) break;\n"
			"    float boundaryNorm = (float)k / (float)slotCount;\n"
			"    if (divVMin >= 0.0 && abs(boundaryNorm - divCenterNorm) < 0.03) continue;\n"
			"    float isSolid = ((boundaryNorm >= startStopVMin && boundaryNorm <= startStopVMax && nearStartSolid > 0.5) || (boundaryNorm >= endStopVMin && boundaryNorm <= endStopVMax && nearEndSolid > 0.5)) ? 1.0 : 0.0;\n"
			"    float lineLong = max(isSolid, dashPattern);\n"
			"    float ld = abs(yCm - boundaryNorm * totalWidthCm) - 5.5;\n"
			"    laneDividerMask = max(laneDividerMask, lineLong * (1.0 - smoothstep(-fwY, fwY, ld)));\n"
			"}\n"
			"if (arcM < stopSetbackM && startStopVMin >= 0.0) { laneDividerMask *= (v >= endStopVMin ? 1.0 : 0.0); }\n"
			"\n"
			"float whiteMask = saturate(max(edgeMask, max(stopMask, laneDividerMask))) * wearMask;\n"
			"float yellowAlpha = saturate(yellowMask) * wearMask;\n"
			"float3 whitePaint = float3(0.86, 0.85, 0.81);\n"
			"float3 yellowPaint = float3(0.90, 0.63, 0.07);\n"
			"float3 color = lerp(baseSurface, whitePaint, whiteMask);\n"
			"color = lerp(color, yellowPaint, yellowAlpha);\n"
			"\n"
			"// 观察态等待热力图渐染 (绿 -> 琥珀 -> 红)\n"
			"if (heatmap > 0.01)\n"
			"{\n"
			"    float3 heatCol = heatmap < 0.5 ? lerp(float3(0.15, 0.72, 0.28), float3(0.95, 0.68, 0.10), heatmap * 2.0) : lerp(float3(0.95, 0.68, 0.10), float3(0.92, 0.14, 0.10), (heatmap - 0.5) * 2.0);\n"
			"    color = lerp(color, heatCol, 0.42 * heatmap);\n"
			"}\n"
			"\n"
			"float totalPaint = saturate(max(whiteMask, yellowAlpha));\n"
			"OutRoughness = lerp(roughness, 0.48, totalPaint);\n"
			"OutNormal = lerp(surfNormal, float3(0.0, 0.0, 1.0), totalPaint * 0.55);\n"
			"float pulse = 0.55 + 0.45 * sin(TimeSec * 4.0);\n"
			"float3 highlightEmissive = float3(0.0, 0.0, 0.0);\n"
			"if (highlightMode > 0.01 && highlightMode <= 1.5)\n"
			"{\n"
			"    highlightEmissive = float3(0.08, 0.62, 0.95) * (saturate(highlightMode) * 0.45 * pulse);\n"
			"}\n"
			"else if (highlightMode > 1.5)\n"
			"{\n"
			"    float isStartSide = (highlightMode < 2.5) ? 1.0 : 0.0;\n"
			"    float inVMin = lerp(endStopVMin, startStopVMin, isStartSide);\n"
			"    float inVMax = lerp(endStopVMax, startStopVMax, isStartSide);\n"
			"    if (inVMin >= 0.0 && inVMax > inVMin + 0.005)\n"
			"    {\n"
			"        float distFromStopM = lerp((segLenM - stopSetbackM) - arcM, arcM - stopSetbackM, isStartSide);\n"
			"        float inVBand = smoothstep(inVMin - 0.002, inVMin + 0.002, v) * (1.0 - smoothstep(inVMax - 0.002, inVMax + 0.002, v));\n"
			"        float behindStop = smoothstep(-0.04, 0.06, distFromStopM);\n"
			"        float inApproach = saturate(inVBand * behindStop);\n"
			"        if (inApproach > 0.001)\n"
			"        {\n"
			"            float approachWidthM = max((inVMax - inVMin) * totalWidthCm * 0.01, 1.0);\n"
			"            float acrossM = (v - inVMin) * totalWidthCm * 0.01;\n"
			"            float laneWidthM = max((totalWidthCm / (float)slotCount) * 0.01, 1.0);\n"
			"            float laneCoord = v * (float)slotCount;\n"
			"            float laneId = floor(laneCoord);\n"
			"            float laneLocalV = frac(laneCoord);\n"
			"            float distToLaneEdgeM = min(laneLocalV, 1.0 - laneLocalV) * laneWidthM;\n"
			"\n"
			"            // 逐车道规整矩形分块：横向严格 1 格 = 1 车道，纵向约 0.75 倍车道宽\n"
			"            float cellLenM = max(laneWidthM * 0.75, 2.4);\n"
			"            float rowCoord = distFromStopM / cellLenM;\n"
			"            float rowId = floor(rowCoord);\n"
			"            float rowFrac = frac(rowCoord);\n"
			"            float distToRowEdgeM = min(rowFrac, 1.0 - rowFrac) * cellLenM;\n"
			"\n"
			"            float fwAcrossM = max(fwY * 0.01, 0.008);\n"
			"            float fwRowM = max(fwArc, 0.01);\n"
			"            float laneRailLine = 1.0 - smoothstep(0.03, 0.03 + fwAcrossM * 1.6, distToLaneEdgeM);\n"
			"            float rowGridLine = 1.0 - smoothstep(0.025, 0.025 + fwRowM * 1.6, distToRowEdgeM);\n"
			"            float outerBorder = saturate((1.0 - smoothstep(0.0, 0.12, acrossM)) + (1.0 - smoothstep(0.0, 0.12, approachWidthM - acrossM)));\n"
			"            float laneInnerRim = exp(-distToLaneEdgeM * 3.8) * 0.30;\n"
			"            float cornerNode = saturate(max(laneRailLine, outerBorder) * rowGridLine);\n"
			"\n"
			"            // 逐车道独立分块错落亮斑 + 停止线导光框 + 沿车流向前推扫光波\n"
			"            float cellRand = frac(sin(dot(float2(laneId, rowId), float2(127.1, 311.7))) * 43758.5453);\n"
			"            float cellPatch = smoothstep(0.45, 0.92, cellRand) * 0.24;\n"
			"            float stopBarGlow = 1.0 - smoothstep(0.0, 0.20, distFromStopM);\n"
			"            float wavePosM = frac(1.0 - TimeSec * 0.32) * max(segLenM - stopSetbackM, 12.0);\n"
			"            float scanWave = exp(-abs(distFromStopM - wavePosM) * 0.38);\n"
			"            float pulseG = 0.72 + 0.28 * sin(TimeSec * 3.6);\n"
			"\n"
			"            // 保护既有白色车道线/停止线与双黄线不被绿膜糊脏\n"
			"            float paintPreserve = 1.0 - totalPaint * 0.78;\n"
			"            float washMask = saturate(0.18 + cellPatch + laneInnerRim + 0.22 * scanWave) * inApproach * paintPreserve * pulseG;\n"
			"            float wireMask = saturate(\n"
			"                rowGridLine * (0.58 + 0.32 * scanWave) * paintPreserve\n"
			"                + max(laneRailLine, outerBorder) * (0.40 + 0.25 * scanWave) * (1.0 - totalPaint * 0.45)\n"
			"                + cornerNode * 0.65\n"
			"                + stopBarGlow * 0.85) * inApproach;\n"
			"\n"
			"            float3 baseGreen = float3(0.02, 0.68, 0.36);\n"
			"            float3 brightMint = float3(0.24, 1.00, 0.68);\n"
			"            float3 gridColor = lerp(baseGreen, brightMint, saturate(wireMask * 0.72 + scanWave * 0.40 + cornerNode * 0.45));\n"
			"\n"
			"            color = lerp(color, gridColor, saturate(max(washMask * 0.56, wireMask * 0.78)));\n"
			"            highlightEmissive = gridColor * ((washMask * 0.36 + wireMask * 0.92) * pulseG);\n"
			"        }\n"
			"    }\n"
			"}\n"
			"OutEmissive = highlightEmissive;\n"
			"return color;"
		);

		UMaterialEditorOnlyData* EditorData = Mat->GetEditorOnlyData();
		EditorData->BaseColor.Connect(0, CustomNode);
		EditorData->Roughness.Connect(1, CustomNode);
		EditorData->Normal.Connect(2, CustomNode);
		EditorData->EmissiveColor.Connect(3, CustomNode);

		return CompileAndSaveMaterial(Mat, OutError) ? Mat : nullptr;
	}

	UMaterial* BuildIntersectionAsphaltMaterial(UTexture2D* MicroDetailTex, FString& OutError)
	{
		UMaterial* Mat = CreateOrResetMaterialAsset(RoadProceduralMatPath, TEXT("M_Road_Intersection_Asphalt"));
		Mat->bUsedWithStaticLighting = true;

		auto* WorldPos = AddMatExpr<UMaterialExpressionWorldPosition>(Mat, -1100, -100);
		auto* WorldPosXY = AddMatExpr<UMaterialExpressionComponentMask>(Mat, -900, -100);
		WorldPosXY->R = true;
		WorldPosXY->G = true;
		WorldPosXY->B = false;
		WorldPosXY->A = false;
		WorldPosXY->Input.Connect(0, WorldPos);

		auto* TileScale = AddMatExpr<UMaterialExpressionConstant>(Mat, -900, 0);
		TileScale->R = 0.0025f;
		auto* MulUV = AddMatExpr<UMaterialExpressionMultiply>(Mat, -700, -60);
		MulUV->A.Connect(0, WorldPosXY);
		MulUV->B.Connect(0, TileScale);

		auto* MicroSample = AddMatExpr<UMaterialExpressionTextureSampleParameter2D>(Mat, -480, -80);
		MicroSample->ParameterName = TEXT("AsphaltMicroDetail");
		MicroSample->Group = TEXT("Textures");
		MicroSample->Texture = MicroDetailTex;
		MicroSample->SamplerType = UMaterialExpressionTextureBase::GetSamplerTypeForTexture(MicroDetailTex);
		MicroSample->Coordinates.Connect(0, MulUV);

		auto* SurfaceTypeParam = AddMatExpr<UMaterialExpressionScalarParameter>(Mat, -480, 120);
		SurfaceTypeParam->ParameterName = TEXT("SurfaceType");
		SurfaceTypeParam->Group = TEXT("RoadSurface");
		SurfaceTypeParam->DefaultValue = 0.0f;

		UTexture2D* AsphaltAlbedoTex = LoadObject<UTexture2D>(nullptr, TEXT("/Game/Megascans/Surfaces/Asphalt_Dried01_2x2/Asphalt_Dried01_C.Asphalt_Dried01_C"));
		UTexture2D* AsphaltNormalTex = LoadObject<UTexture2D>(nullptr, TEXT("/Game/Megascans/Surfaces/Asphalt_Dried01_2x2/Asphalt_Dried01_N.Asphalt_Dried01_N"));
		UTexture2D* AsphaltAOMRDTex = LoadObject<UTexture2D>(nullptr, TEXT("/Game/Megascans/Surfaces/Asphalt_Dried01_2x2/Asphalt_Dried01_AOMRD.Asphalt_Dried01_AOMRD"));
		const bool bHasMegascansAsphalt = (AsphaltAlbedoTex != nullptr && AsphaltNormalTex != nullptr && AsphaltAOMRDTex != nullptr);

		auto* PBRTileScale = AddMatExpr<UMaterialExpressionScalarParameter>(Mat, -900, -320);
		PBRTileScale->ParameterName = TEXT("AsphaltPBRTileScale");
		PBRTileScale->Group = TEXT("RoadSurface");
		PBRTileScale->DefaultValue = 0.0045f;

		auto* PBRUVMul = AddMatExpr<UMaterialExpressionMultiply>(Mat, -700, -320);
		PBRUVMul->A.Connect(0, WorldPosXY);
		PBRUVMul->B.Connect(0, PBRTileScale);

		auto* UsePBRParam = AddMatExpr<UMaterialExpressionScalarParameter>(Mat, -480, 220);
		UsePBRParam->ParameterName = TEXT("UsePBRAsphalt");
		UsePBRParam->Group = TEXT("RoadSurface");
		UsePBRParam->DefaultValue = bHasMegascansAsphalt ? 1.0f : 0.0f;

		UMaterialExpression* AsphaltAlbedoExpr = MicroSample;
		UMaterialExpression* AsphaltNormalExpr = nullptr;
		UMaterialExpression* AsphaltAORMExpr = MicroSample;
		if (bHasMegascansAsphalt)
		{
			auto* AlbedoSample = AddMatExpr<UMaterialExpressionTextureSampleParameter2D>(Mat, -480, -480);
			AlbedoSample->ParameterName = TEXT("AsphaltAlbedo");
			AlbedoSample->Group = TEXT("Textures");
			AlbedoSample->Texture = AsphaltAlbedoTex;
			AlbedoSample->SamplerType = UMaterialExpressionTextureBase::GetSamplerTypeForTexture(AsphaltAlbedoTex);
			AlbedoSample->Coordinates.Connect(0, PBRUVMul);
			AsphaltAlbedoExpr = AlbedoSample;

			auto* NormalSample = AddMatExpr<UMaterialExpressionTextureSampleParameter2D>(Mat, -480, -340);
			NormalSample->ParameterName = TEXT("AsphaltNormal");
			NormalSample->Group = TEXT("Textures");
			NormalSample->Texture = AsphaltNormalTex;
			NormalSample->SamplerType = UMaterialExpressionTextureBase::GetSamplerTypeForTexture(AsphaltNormalTex);
			NormalSample->Coordinates.Connect(0, PBRUVMul);
			AsphaltNormalExpr = NormalSample;

			auto* AORMSample = AddMatExpr<UMaterialExpressionTextureSampleParameter2D>(Mat, -480, -210);
			AORMSample->ParameterName = TEXT("AsphaltAOMRD");
			AORMSample->Group = TEXT("Textures");
			AORMSample->Texture = AsphaltAOMRDTex;
			AORMSample->SamplerType = UMaterialExpressionTextureBase::GetSamplerTypeForTexture(AsphaltAOMRDTex);
			AORMSample->Coordinates.Connect(0, PBRUVMul);
			AsphaltAORMExpr = AORMSample;
		}
		else
		{
			auto* FlatNormal = AddMatExpr<UMaterialExpressionConstant3Vector>(Mat, -480, -300);
			FlatNormal->Constant = FLinearColor(0.0f, 0.0f, 1.0f);
			AsphaltNormalExpr = FlatNormal;
		}

		auto* CustomShade = AddMatExpr<UMaterialExpressionCustom>(Mat, -220, -40);
		CustomShade->Description = TEXT("IntersectionRealisticSurface");
		CustomShade->OutputType = CMOT_Float3;
		FCustomOutput& RoughOut = CustomShade->AdditionalOutputs.AddDefaulted_GetRef();
		RoughOut.OutputName = TEXT("OutRoughness");
		RoughOut.OutputType = CMOT_Float1;
		FCustomOutput& NormalOut = CustomShade->AdditionalOutputs.AddDefaulted_GetRef();
		NormalOut.OutputName = TEXT("OutNormal");
		NormalOut.OutputType = CMOT_Float3;
		RebuildCustomOutputsLocal(CustomShade);

		auto AddIn = [CustomShade](const TCHAR* Name, UMaterialExpression* Expr)
		{
			FCustomInput& In = CustomShade->Inputs.AddDefaulted_GetRef();
			In.InputName = Name;
			In.Input.Connect(0, Expr);
		};
		AddIn(TEXT("MicroSample"), MicroSample);
		AddIn(TEXT("WorldXY"), WorldPosXY);
		AddIn(TEXT("SurfaceType"), SurfaceTypeParam);
		AddIn(TEXT("AsphaltAlbedo"), AsphaltAlbedoExpr);
		AddIn(TEXT("AsphaltNormal"), AsphaltNormalExpr);
		AddIn(TEXT("AsphaltAORM"), AsphaltAORMExpr);
		AddIn(TEXT("UsePBRAsphalt"), UsePBRParam);

		CustomShade->Code = TEXT(
			"float microTex = dot(MicroSample.rgb, float3(0.333, 0.333, 0.334));\n"
			"float2 pFine = WorldXY * 0.22;\n"
			"float2 iFine = floor(pFine); float2 fFine = frac(pFine); float2 uFine = fFine * fFine * (3.0 - 2.0 * fFine);\n"
			"float nFine = lerp(lerp(frac(sin(dot(iFine + float2(0,0), float2(127.1, 311.7))) * 43758.5453), frac(sin(dot(iFine + float2(1,0), float2(127.1, 311.7))) * 43758.5453), uFine.x),\n"
			"                   lerp(frac(sin(dot(iFine + float2(0,1), float2(127.1, 311.7))) * 43758.5453), frac(sin(dot(iFine + float2(1,1), float2(127.1, 311.7))) * 43758.5453), uFine.x), uFine.y);\n"
			"float2 pMid = WorldXY * 0.028;\n"
			"float2 iMid = floor(pMid); float2 fMid = frac(pMid); float2 uMid = fMid * fMid * (3.0 - 2.0 * fMid);\n"
			"float nMid = lerp(lerp(frac(sin(dot(iMid + float2(0,0), float2(269.5, 183.3))) * 43758.5453), frac(sin(dot(iMid + float2(1,0), float2(269.5, 183.3))) * 43758.5453), uMid.x),\n"
			"                  lerp(frac(sin(dot(iMid + float2(0,1), float2(269.5, 183.3))) * 43758.5453), frac(sin(dot(iMid + float2(1,1), float2(269.5, 183.3))) * 43758.5453), uMid.x), uMid.y);\n"
			"float2 pMacro = WorldXY * 0.0022;\n"
			"float2 iMacro = floor(pMacro); float2 fMacro = frac(pMacro); float2 uMacro = fMacro * fMacro * (3.0 - 2.0 * fMacro);\n"
			"float nMacro = lerp(lerp(frac(sin(dot(iMacro + float2(0,0), float2(419.2, 371.9))) * 43758.5453), frac(sin(dot(iMacro + float2(1,0), float2(419.2, 371.9))) * 43758.5453), uMacro.x),\n"
			"                    lerp(frac(sin(dot(iMacro + float2(0,1), float2(419.2, 371.9))) * 43758.5453), frac(sin(dot(iMacro + float2(1,1), float2(419.2, 371.9))) * 43758.5453), uMacro.x), uMacro.y);\n"
			"float speckle = step(0.78, frac(sin(dot(floor(WorldXY * 0.65), float2(12.9898, 78.233))) * 43758.5453));\n"
			"float detailCombo = saturate(microTex * 0.45 + nFine * 0.35 + nMid * 0.20);\n"
			"\n"
			"float usePBR = saturate(UsePBRAsphalt);\n"
			"float3 asphaltCol = lerp(float3(0.036, 0.039, 0.045), float3(0.088, 0.092, 0.102), detailCombo) * lerp(0.84, 1.15, nMacro);\n"
			"asphaltCol += float3(0.022, 0.021, 0.020) * speckle;\n"
			"float3 pbrCol = AsphaltAlbedo * lerp(0.72, 1.08, saturate(AsphaltAORM.r)) * lerp(0.86, 1.12, nMacro) * 0.72;\n"
			"asphaltCol = lerp(asphaltCol, pbrCol, usePBR);\n"
			"float3 concreteCol = lerp(float3(0.32, 0.315, 0.30), float3(0.47, 0.46, 0.435), detailCombo) * lerp(0.88, 1.08, nMacro);\n"
			"\n"
			"float useConcrete = saturate(SurfaceType);\n"
			"float heightVal = detailCombo * 0.65 + speckle * 0.35;\n"
			"float2 dH = float2(ddx(heightVal), ddy(heightVal));\n"
			"float3 procNorm = normalize(float3(-dH.x * 0.45, -dH.y * 0.45, 1.0));\n"
			"float3 pbrNorm = normalize(float3(AsphaltNormal.xy * 0.85, max(AsphaltNormal.z, 0.25)));\n"
			"float asphaltRough = lerp(lerp(0.92, 0.76, detailCombo), clamp(lerp(0.56, 0.94, saturate(AsphaltAORM.b)), 0.46, 0.96), usePBR);\n"
			"OutRoughness = clamp(lerp(asphaltRough, lerp(0.88, 0.74, detailCombo), useConcrete), 0.46, 0.96);\n"
			"OutNormal = normalize(lerp(lerp(procNorm, pbrNorm, usePBR), procNorm, useConcrete));\n"
			"return lerp(asphaltCol, concreteCol, useConcrete);"
		);

		UMaterialEditorOnlyData* EditorData = Mat->GetEditorOnlyData();
		EditorData->BaseColor.Connect(0, CustomShade);
		EditorData->Roughness.Connect(1, CustomShade);
		EditorData->Normal.Connect(2, CustomShade);

		return CompileAndSaveMaterial(Mat, OutError) ? Mat : nullptr;
	}

	UMaterialInstanceConstant* CreateSurfaceModeMIC(
		UMaterial* ParentMat,
		const FString& InstanceName,
		const float SurfaceTypeVal,
		FString& OutError)
	{
		if (!ParentMat)
		{
			OutError = FString::Printf(TEXT("CreateSurfaceModeMIC ParentMat 为空: %s"), *InstanceName);
			return nullptr;
		}
		const FString PackagePath = FString::Printf(TEXT("%s/%s"), RoadProceduralMatPath, *InstanceName);
		UPackage* Pkg = CreatePackage(*PackagePath);
		Pkg->FullyLoad();

		UMaterialInstanceConstantFactoryNew* Factory = NewObject<UMaterialInstanceConstantFactoryNew>();
		Factory->InitialParent = ParentMat;

		UMaterialInstanceConstant* MIC = Cast<UMaterialInstanceConstant>(Factory->FactoryCreateNew(
			UMaterialInstanceConstant::StaticClass(),
			Pkg,
			FName(*InstanceName),
			RF_Public | RF_Standalone,
			nullptr,
			GWarn));

		MIC->SetParentEditorOnly(ParentMat);
		MIC->SetScalarParameterValueEditorOnly(FMaterialParameterInfo(TEXT("SurfaceType")), SurfaceTypeVal);
		MIC->PostEditChange();
		MIC->MarkPackageDirty();
		FAssetRegistryModule::AssetCreated(MIC);
		return SaveGeneratedPackage(MIC, OutError) ? MIC : nullptr;
	}

	bool UpgradeConcreteMaterialAsset(
		const TCHAR* AssetObjectPath,
		UTexture2D* MicroDetailTex,
		const FLinearColor& DarkTone,
		const FLinearColor& LightTone,
		const float SlabPitchCm,
		FString& OutError)
	{
		UMaterial* Mat = LoadObject<UMaterial>(nullptr, AssetObjectPath);
		if (!Mat)
		{
			return true; // 可选资产不存在则跳过
		}

		ResetExistingMaterialGraph(Mat);
		Mat->bUsedWithSplineMeshes = true;
		Mat->bUsedWithInstancedStaticMeshes = true;
		Mat->bUsedWithStaticLighting = true;

		auto* WorldPos = AddMatExpr<UMaterialExpressionWorldPosition>(Mat, -900, -100);
		auto* WorldPosXY = AddMatExpr<UMaterialExpressionComponentMask>(Mat, -720, -100);
		WorldPosXY->R = true;
		WorldPosXY->G = true;
		WorldPosXY->B = false;
		WorldPosXY->A = false;
		WorldPosXY->Input.Connect(0, WorldPos);

		auto* TileScale = AddMatExpr<UMaterialExpressionConstant>(Mat, -720, 0);
		TileScale->R = 0.004f;
		auto* MulUV = AddMatExpr<UMaterialExpressionMultiply>(Mat, -540, -60);
		MulUV->A.Connect(0, WorldPosXY);
		MulUV->B.Connect(0, TileScale);

		auto* MicroSample = AddMatExpr<UMaterialExpressionTextureSampleParameter2D>(Mat, -360, -80);
		MicroSample->ParameterName = TEXT("ConcreteDetail");
		MicroSample->Texture = MicroDetailTex;
		MicroSample->SamplerType = UMaterialExpressionTextureBase::GetSamplerTypeForTexture(MicroDetailTex);
		MicroSample->Coordinates.Connect(0, MulUV);

		auto* TexCoord = AddMatExpr<UMaterialExpressionTextureCoordinate>(Mat, -540, 120);
		auto* Custom = AddMatExpr<UMaterialExpressionCustom>(Mat, -140, -40);
		Custom->Description = TEXT("RealisticConcreteSurface");
		Custom->OutputType = CMOT_Float3;
		FCustomOutput& RoughOut = Custom->AdditionalOutputs.AddDefaulted_GetRef();
		RoughOut.OutputName = TEXT("OutRoughness");
		RoughOut.OutputType = CMOT_Float1;
		FCustomOutput& NormOut = Custom->AdditionalOutputs.AddDefaulted_GetRef();
		NormOut.OutputName = TEXT("OutNormal");
		NormOut.OutputType = CMOT_Float3;
		RebuildCustomOutputsLocal(Custom);

		auto AddCIn = [Custom](const TCHAR* Name, UMaterialExpression* Expr)
		{
			FCustomInput& In = Custom->Inputs.AddDefaulted_GetRef();
			In.InputName = Name;
			In.Input.Connect(0, Expr);
		};
		AddCIn(TEXT("MicroSample"), MicroSample);
		AddCIn(TEXT("WorldXY"), WorldPosXY);
		AddCIn(TEXT("UV"), TexCoord);

		Custom->Code = FString::Printf(
			TEXT("float micro = dot(MicroSample.rgb, float3(0.333, 0.333, 0.334));\n"
			"float2 p = WorldXY * 0.14;\n"
			"float2 ip = floor(p); float2 fp = frac(p); float2 up = fp * fp * (3.0 - 2.0 * fp);\n"
			"float nFine = lerp(lerp(frac(sin(dot(ip + float2(0,0), float2(127.1, 311.7))) * 43758.5453), frac(sin(dot(ip + float2(1,0), float2(127.1, 311.7))) * 43758.5453), up.x),\n"
			"                   lerp(frac(sin(dot(ip + float2(0,1), float2(127.1, 311.7))) * 43758.5453), frac(sin(dot(ip + float2(1,1), float2(127.1, 311.7))) * 43758.5453), up.x), up.y);\n"
			"float detail = saturate(micro * 0.55 + nFine * 0.45);\n"
			"float jointPitch = %.2f;\n"
			"float jointMask = 0.0;\n"
			"if (jointPitch > 5.0)\n"
			"{\n"
			"    float2 modUV = abs(fmod(abs(WorldXY), jointPitch) - jointPitch * 0.5);\n"
			"    float dEdge = min(jointPitch * 0.5 - modUV.x, jointPitch * 0.5 - modUV.y);\n"
			"    jointMask = 1.0 - smoothstep(0.3, 1.4, dEdge);\n"
			"}\n"
			"float3 colDark = float3(%.4f, %.4f, %.4f);\n"
			"float3 colLight = float3(%.4f, %.4f, %.4f);\n"
			"float3 col = lerp(colDark, colLight, detail);\n"
			"col = lerp(col, colDark * 0.48, jointMask * 0.85);\n"
			"float h = detail - jointMask * 1.2;\n"
			"float2 dH = float2(ddx(h), ddy(h));\n"
			"OutRoughness = clamp(lerp(0.90, 0.76, detail) + jointMask * 0.08, 0.5, 0.96);\n"
			"OutNormal = normalize(float3(-dH.x * 0.4, -dH.y * 0.4, 1.0));\n"
			"return col;"),
			SlabPitchCm,
			DarkTone.R, DarkTone.G, DarkTone.B,
			LightTone.R, LightTone.G, LightTone.B);

		UMaterialEditorOnlyData* EditorData = Mat->GetEditorOnlyData();
		EditorData->BaseColor.Connect(0, Custom);
		EditorData->Roughness.Connect(1, Custom);
		EditorData->Normal.Connect(2, Custom);

		return CompileAndSaveMaterial(Mat, OutError);
	}

	bool UpgradeTrafficSignalLensMaterial(
		const TCHAR* AssetObjectPath,
		const FLinearColor& LensColor,
		const float EmissiveMult,
		const int32 CustomDataChannelIndex,
		const float DefaultActiveValue,
		const bool bSupportDirectionSymbols,
		FString& OutError)
	{
		UMaterial* Mat = LoadObject<UMaterial>(nullptr, AssetObjectPath);
		if (!Mat)
		{
			OutError = FString::Printf(TEXT("未找到信号灯灯盘材质: %s"), AssetObjectPath);
			return false;
		}

		UClass* PerInstScalarClass = StaticLoadClass(UMaterialExpression::StaticClass(), nullptr, TEXT("/Script/Engine.MaterialExpressionPerInstanceCustomData"));
		if (!PerInstScalarClass)
		{
			OutError = TEXT("无法加载 UMaterialExpressionPerInstanceCustomData");
			return false;
		}

		ResetExistingMaterialGraph(Mat);
		Mat->bUsedWithInstancedStaticMeshes = true;
		Mat->bUsedWithSplineMeshes = true;
		Mat->bUsedWithStaticLighting = true;

		auto* TexCoord = AddMatExpr<UMaterialExpressionTextureCoordinate>(Mat, -520, -40);
		UMaterialExpression* ActiveMaskExpr = NewObject<UMaterialExpression>(Mat, PerInstScalarClass);
		ActiveMaskExpr->MaterialExpressionEditorX = -520;
		ActiveMaskExpr->MaterialExpressionEditorY = 120;
		if (FProperty* Prop = PerInstScalarClass->FindPropertyByName(TEXT("DataIndex")))
		{
			CastFieldChecked<FNumericProperty>(Prop)->SetIntPropertyValue(
				Prop->ContainerPtrToValuePtr<void>(ActiveMaskExpr),
				static_cast<uint64>(CustomDataChannelIndex));
		}
		if (FProperty* Prop = PerInstScalarClass->FindPropertyByName(TEXT("ConstDefaultValue")))
		{
			CastFieldChecked<FFloatProperty>(Prop)->SetFloatingPointPropertyValue(
				Prop->ContainerPtrToValuePtr<void>(ActiveMaskExpr),
				static_cast<double>(DefaultActiveValue));
		}
		Mat->GetExpressionCollection().AddExpression(ActiveMaskExpr);

		auto* Custom = AddMatExpr<UMaterialExpressionCustom>(Mat, -220, -40);
		Custom->Description = TEXT("CNTrafficSignalLEDLens");
		Custom->OutputType = CMOT_Float3;
		FCustomOutput& RoughOut = Custom->AdditionalOutputs.AddDefaulted_GetRef();
		RoughOut.OutputName = TEXT("OutRoughness");
		RoughOut.OutputType = CMOT_Float1;
		FCustomOutput& EmissiveOut = Custom->AdditionalOutputs.AddDefaulted_GetRef();
		EmissiveOut.OutputName = TEXT("OutEmissive");
		EmissiveOut.OutputType = CMOT_Float3;
		RebuildCustomOutputsLocal(Custom);

		FCustomInput& UVIn = Custom->Inputs.AddDefaulted_GetRef();
		UVIn.InputName = TEXT("UV");
		UVIn.Input.Connect(0, TexCoord);

		FCustomInput& ActiveIn = Custom->Inputs.AddDefaulted_GetRef();
		ActiveIn.InputName = TEXT("ActiveMask");
		ActiveIn.Input.Connect(0, ActiveMaskExpr);

		if (bSupportDirectionSymbols)
		{
			UMaterialExpression* SymbolModeExpr = NewObject<UMaterialExpression>(Mat, PerInstScalarClass);
			SymbolModeExpr->MaterialExpressionEditorX = -520;
			SymbolModeExpr->MaterialExpressionEditorY = 260;
			if (FProperty* Prop = PerInstScalarClass->FindPropertyByName(TEXT("DataIndex")))
			{
				CastFieldChecked<FNumericProperty>(Prop)->SetIntPropertyValue(
					Prop->ContainerPtrToValuePtr<void>(SymbolModeExpr),
					static_cast<uint64>(3));
			}
			if (FProperty* Prop = PerInstScalarClass->FindPropertyByName(TEXT("ConstDefaultValue")))
			{
				CastFieldChecked<FFloatProperty>(Prop)->SetFloatingPointPropertyValue(
					Prop->ContainerPtrToValuePtr<void>(SymbolModeExpr),
					0.0);
			}
			Mat->GetExpressionCollection().AddExpression(SymbolModeExpr);

			auto* WorldPos = AddMatExpr<UMaterialExpressionWorldPosition>(Mat, -760, 400);
			auto* ToInstPos = AddMatExpr<UMaterialExpressionTransformPosition>(Mat, -520, 400);
			ToInstPos->TransformSourceType = TRANSFORMPOSSOURCE_World;
			ToInstPos->TransformType = TRANSFORMPOSSOURCE_Instance;
			ToInstPos->Input.Connect(0, WorldPos);

			FCustomInput& SymbolIn = Custom->Inputs.AddDefaulted_GetRef();
			SymbolIn.InputName = TEXT("SymbolMode");
			SymbolIn.Input.Connect(0, SymbolModeExpr);

			FCustomInput& LocalPosIn = Custom->Inputs.AddDefaulted_GetRef();
			LocalPosIn.InputName = TEXT("LocalPos");
			LocalPosIn.Input.Connect(0, ToInstPos);

			Custom->Code = FString::Printf(
				TEXT("float3 c = float3(%.4f, %.4f, %.4f);\n"
				"float active = saturate(ActiveMask);\n"
				"float cy = round(LocalPos.y / 38.0) * 38.0;\n"
				"float cz = round(LocalPos.z / 38.0) * 38.0;\n"
				"float2 p = float2(LocalPos.y - cy, LocalPos.z - cz) / 14.0;\n"
				"float r = length(p);\n"
				"float discMask = 1.0 - smoothstep(0.84, 0.94, r);\n"
				"int sym = (int)floor(SymbolMode + 0.5);\n"
				"float shapeMask = discMask;\n"
				"if (sym > 0)\n"
				"{\n"
				"    float2 q = p;\n"
				"    if (sym == 2) { q = float2(p.y, -p.x); }\n"
				"    else if (sym == 3) { q = float2(-p.y, p.x); }\n"
				"    float2 ds = abs(q - float2(0.0, -0.14)) - float2(0.145, 0.48);\n"
				"    float dShaft = length(max(ds, 0.0)) + min(max(ds.x, ds.y), 0.0);\n"
				"    float2 pa = float2(abs(q.x), q.y) - float2(0.0, 0.64);\n"
				"    float2 ba = float2(0.50, -0.50);\n"
				"    float h = saturate(dot(pa, ba) / dot(ba, ba));\n"
				"    float dHead = length(pa - ba * h) - 0.135;\n"
				"    float dArrow = min(dShaft, dHead);\n"
				"    shapeMask = (1.0 - smoothstep(-0.04, 0.04, dArrow)) * discMask;\n"
				"}\n"
				"float2 g = frac(p * 7.5) - 0.5;\n"
				"float dotMask = 1.0 - smoothstep(0.18, 0.46, length(g));\n"
				"float ledBoost = lerp(0.60, 1.35, dotMask);\n"
				"float litMask = active * shapeMask;\n"
				"float arrowGain = (sym > 0) ? 1.35 : 1.0;\n"
				"float3 offBase = c * 0.025 + float3(0.015, 0.015, 0.018);\n"
				"float3 onBase = c * 0.24;\n"
				"OutRoughness = lerp(0.28, 0.12, litMask);\n"
				"OutEmissive = c * (%.2f * arrowGain * ledBoost * litMask);\n"
				"return lerp(offBase, onBase, litMask);"),
				LensColor.R, LensColor.G, LensColor.B,
				EmissiveMult);
		}
		else
		{
			Custom->Code = FString::Printf(
				TEXT("float3 c = float3(%.4f, %.4f, %.4f);\n"
				"float active = saturate(ActiveMask);\n"
				"float2 g = frac(UV * 16.0) - 0.5;\n"
				"float dotMask = 1.0 - smoothstep(0.18, 0.46, length(g));\n"
				"float ledBoost = lerp(0.55, 1.35, dotMask);\n"
				"float3 offBase = c * 0.03 + float3(0.015, 0.015, 0.018);\n"
				"float3 onBase = c * 0.22;\n"
				"OutRoughness = lerp(0.28, 0.12, active);\n"
				"OutEmissive = c * (%.2f * ledBoost * active);\n"
				"return lerp(offBase, onBase, active);"),
				LensColor.R, LensColor.G, LensColor.B,
				EmissiveMult);
		}

		UMaterialEditorOnlyData* EditorData = Mat->GetEditorOnlyData();
		EditorData->BaseColor.Connect(0, Custom);
		EditorData->Roughness.Connect(1, Custom);
		EditorData->EmissiveColor.Connect(2, Custom);

		return CompileAndSaveMaterial(Mat, OutError);
	}

	bool UpgradeTrafficSignalCountdownMaterial(const TCHAR* AssetObjectPath, FString& OutError)
	{
		UMaterial* Mat = LoadObject<UMaterial>(nullptr, AssetObjectPath);
		if (!Mat)
		{
			OutError = FString::Printf(TEXT("未找到信号灯倒计时材质: %s"), AssetObjectPath);
			return false;
		}

		UClass* PerInstScalarClass = StaticLoadClass(UMaterialExpression::StaticClass(), nullptr, TEXT("/Script/Engine.MaterialExpressionPerInstanceCustomData"));
		if (!PerInstScalarClass)
		{
			OutError = TEXT("无法加载 UMaterialExpressionPerInstanceCustomData");
			return false;
		}

		ResetExistingMaterialGraph(Mat);
		Mat->bUsedWithInstancedStaticMeshes = true;
		Mat->bUsedWithSplineMeshes = true;
		Mat->bUsedWithStaticLighting = true;

		auto AddCustomDataNode = [&](const uint64 DataIdx, const float DefaultVal, const int32 PosY) -> UMaterialExpression*
		{
			UMaterialExpression* Node = NewObject<UMaterialExpression>(Mat, PerInstScalarClass);
			Node->MaterialExpressionEditorX = -520;
			Node->MaterialExpressionEditorY = PosY;
			if (FProperty* Prop = PerInstScalarClass->FindPropertyByName(TEXT("DataIndex")))
			{
				CastFieldChecked<FNumericProperty>(Prop)->SetIntPropertyValue(Prop->ContainerPtrToValuePtr<void>(Node), DataIdx);
			}
			if (FProperty* Prop = PerInstScalarClass->FindPropertyByName(TEXT("ConstDefaultValue")))
			{
				CastFieldChecked<FFloatProperty>(Prop)->SetFloatingPointPropertyValue(Prop->ContainerPtrToValuePtr<void>(Node), static_cast<double>(DefaultVal));
			}
			Mat->GetExpressionCollection().AddExpression(Node);
			return Node;
		};

		UMaterialExpression* TensExpr = AddCustomDataNode(0, 2.0f, -60);
		UMaterialExpression* OnesExpr = AddCustomDataNode(1, 5.0f, 40);
		UMaterialExpression* ColorExpr = AddCustomDataNode(2, 2.0f, 140);
		UMaterialExpression* ActiveExpr = AddCustomDataNode(3, 1.0f, 240);

		auto* WorldPos = AddMatExpr<UMaterialExpressionWorldPosition>(Mat, -760, 360);
		auto* ToInstPos = AddMatExpr<UMaterialExpressionTransformPosition>(Mat, -520, 360);
		ToInstPos->TransformSourceType = TRANSFORMPOSSOURCE_World;
		ToInstPos->TransformType = TRANSFORMPOSSOURCE_Instance;
		ToInstPos->Input.Connect(0, WorldPos);

		auto* Custom = AddMatExpr<UMaterialExpressionCustom>(Mat, -200, 40);
		Custom->Description = TEXT("CNTrafficSignalCountdown7Seg");
		Custom->OutputType = CMOT_Float3;
		FCustomOutput& RoughOut = Custom->AdditionalOutputs.AddDefaulted_GetRef();
		RoughOut.OutputName = TEXT("OutRoughness");
		RoughOut.OutputType = CMOT_Float1;
		FCustomOutput& EmissiveOut = Custom->AdditionalOutputs.AddDefaulted_GetRef();
		EmissiveOut.OutputName = TEXT("OutEmissive");
		EmissiveOut.OutputType = CMOT_Float3;
		RebuildCustomOutputsLocal(Custom);

		auto AddCustomIn = [Custom](const TCHAR* Name, UMaterialExpression* Src)
		{
			FCustomInput& In = Custom->Inputs.AddDefaulted_GetRef();
			In.InputName = Name;
			In.Input.Connect(0, Src);
		};
		AddCustomIn(TEXT("TensDigit"), TensExpr);
		AddCustomIn(TEXT("OnesDigit"), OnesExpr);
		AddCustomIn(TEXT("ColorMode"), ColorExpr);
		AddCustomIn(TEXT("ActiveMask"), ActiveExpr);
		AddCustomIn(TEXT("LocalPos"), ToInstPos);

		Custom->Code = TEXT(
			"float active = saturate(ActiveMask);\n"
			"float3 ledColor = (ColorMode < 0.5) ? float3(1.0, 0.14, 0.08) : ((ColorMode < 1.5) ? float3(1.0, 0.68, 0.05) : float3(0.08, 0.95, 0.42));\n"
			"float u = LocalPos.y / 23.0;\n"
			"float v = LocalPos.z / 30.0;\n"
			"bool bLeft = (u < 0.0);\n"
			"int digitVal = bLeft ? (int)floor(TensDigit + 0.5) : (int)floor(OnesDigit + 0.5);\n"
			"float dx = bLeft ? ((u + 0.42) / 0.36) : ((u - 0.42) / 0.36);\n"
			"float dy = v / 0.72;\n"
			"float lit = 0.0;\n"
			"if (active > 0.5 && LocalPos.x < -23.5 && digitVal >= 0 && digitVal <= 9 && abs(dx) <= 1.15 && abs(dy) <= 1.15)\n"
			"{\n"
			"    int segMask = 0;\n"
			"    if (digitVal == 0) segMask = 63;\n"
			"    else if (digitVal == 1) segMask = 6;\n"
			"    else if (digitVal == 2) segMask = 91;\n"
			"    else if (digitVal == 3) segMask = 79;\n"
			"    else if (digitVal == 4) segMask = 102;\n"
			"    else if (digitVal == 5) segMask = 109;\n"
			"    else if (digitVal == 6) segMask = 125;\n"
			"    else if (digitVal == 7) segMask = 7;\n"
			"    else if (digitVal == 8) segMask = 127;\n"
			"    else segMask = 111;\n"
			"    float t = 0.145;\n"
			"    float dMin = 10.0;\n"
			"    if ((segMask & 1) != 0)  dMin = min(dMin, length(float2(max(abs(dx) - 0.42, 0.0), dy - 0.80)) - t);\n"
			"    if ((segMask & 2) != 0)  dMin = min(dMin, length(float2(dx - 0.56, max(abs(dy - 0.40) - 0.24, 0.0))) - t);\n"
			"    if ((segMask & 4) != 0)  dMin = min(dMin, length(float2(dx - 0.56, max(abs(dy + 0.40) - 0.24, 0.0))) - t);\n"
			"    if ((segMask & 8) != 0)  dMin = min(dMin, length(float2(max(abs(dx) - 0.42, 0.0), dy + 0.80)) - t);\n"
			"    if ((segMask & 16) != 0) dMin = min(dMin, length(float2(dx + 0.56, max(abs(dy + 0.40) - 0.24, 0.0))) - t);\n"
			"    if ((segMask & 32) != 0) dMin = min(dMin, length(float2(dx + 0.56, max(abs(dy - 0.40) - 0.24, 0.0))) - t);\n"
			"    if ((segMask & 64) != 0) dMin = min(dMin, length(float2(max(abs(dx) - 0.42, 0.0), dy)) - t);\n"
			"    float2 g = frac(float2(dx, dy) * 7.0) - 0.5;\n"
			"    float dotBoost = lerp(0.70, 1.35, 1.0 - smoothstep(0.18, 0.46, length(g)));\n"
			"    lit = (1.0 - smoothstep(-0.04, 0.04, dMin)) * dotBoost;\n"
			"}\n"
			"float3 offBase = float3(0.012, 0.014, 0.016);\n"
			"OutRoughness = lerp(0.32, 0.14, saturate(lit));\n"
			"OutEmissive = ledColor * (6.0 * lit);\n"
			"return lerp(offBase, ledColor * 0.25, saturate(lit));"
		);

		UMaterialEditorOnlyData* EditorData = Mat->GetEditorOnlyData();
		EditorData->BaseColor.Connect(0, Custom);
		EditorData->Roughness.Connect(1, Custom);
		EditorData->EmissiveColor.Connect(2, Custom);

		return CompileAndSaveMaterial(Mat, OutError);
	}

	bool UpgradeAllTrafficSignalLensMaterials(FString& OutError)
	{
		return UpgradeTrafficSignalLensMaterial(TEXT("/Game/Blender2UE/TrafficLightKit/Meshes/M_TL_Lens_Red.M_TL_Lens_Red"), FLinearColor(1.0f, 0.12f, 0.08f), 5.0f, 0, 1.0f, true, OutError)
			&& UpgradeTrafficSignalLensMaterial(TEXT("/Game/Blender2UE/TrafficLightKit/Meshes/M_TL_Lens_Yellow.M_TL_Lens_Yellow"), FLinearColor(1.0f, 0.68f, 0.04f), 4.2f, 1, 0.0f, true, OutError)
			&& UpgradeTrafficSignalLensMaterial(TEXT("/Game/Blender2UE/TrafficLightKit/Meshes/M_TL_Lens_Green.M_TL_Lens_Green"), FLinearColor(0.08f, 0.94f, 0.38f), 5.0f, 2, 0.0f, true, OutError)
			&& UpgradeTrafficSignalLensMaterial(TEXT("/Game/Blender2UE/TrafficLightKit/Meshes/M_TL_Ped_Red.M_TL_Ped_Red"), FLinearColor(1.0f, 0.12f, 0.08f), 3.5f, 0, 1.0f, false, OutError)
			&& UpgradeTrafficSignalLensMaterial(TEXT("/Game/Blender2UE/TrafficLightKit/Meshes/M_TL_Ped_Green.M_TL_Ped_Green"), FLinearColor(0.08f, 0.94f, 0.38f), 3.5f, 2, 0.0f, false, OutError)
			&& UpgradeTrafficSignalCountdownMaterial(TEXT("/Game/Blender2UE/TrafficLightKit/Meshes/M_TL_Countdown_Screen.M_TL_Countdown_Screen"), OutError);
	}

	void RepairMeterScaleStaticMeshesInDirs(TConstArrayView<const TCHAR*> MeshDirs, TArray<FString>& OutErrors)
	{
		FAssetRegistryModule& ARM = FModuleManager::LoadModuleChecked<FAssetRegistryModule>(TEXT("AssetRegistry"));
		int32 ScaledMeshCount = 0;

		for (const TCHAR* DirPath : MeshDirs)
		{
			TArray<FAssetData> Assets;
			ARM.Get().GetAssetsByPath(FName(DirPath), Assets, false);
			for (const FAssetData& AD : Assets)
			{
				if (AD.AssetClassPath.GetAssetName() != FName(TEXT("StaticMesh")))
				{
					continue;
				}
				UStaticMesh* SM = Cast<UStaticMesh>(AD.GetAsset());
				if (!SM || SM->GetNumSourceModels() == 0)
				{
					continue;
				}
				const FVector BoundsSize = SM->GetBoundingBox().GetSize();
				const float MaxDim = BoundsSize.GetMax();
				// 若 MaxDim 处于 0.01~25cm，说明仍停留在未放大 100x 的米制尺度，幂等执行 BuildScale3D *= 100
				if (MaxDim > 0.01f && MaxDim < 25.0f)
				{
					SM->Modify();
					for (int32 LodIdx = 0; LodIdx < SM->GetNumSourceModels(); ++LodIdx)
					{
						FStaticMeshSourceModel& SrcModel = SM->GetSourceModel(LodIdx);
						SrcModel.BuildSettings.BuildScale3D *= 100.0;
					}
					SM->Build(false);
					SM->PostEditChange();
					SM->MarkPackageDirty();

					FString SaveErr;
					if (!SaveGeneratedPackage(SM, SaveErr))
					{
						OutErrors.Add(SaveErr);
					}
					else
					{
						++ScaledMeshCount;
						UE_LOG(LogRoadProceduralGen, Log,
							TEXT("[100x SCALE FIX] %s: 原尺寸 %.2fcm -> 修复后 %.2fcm"),
							*SM->GetName(),
							MaxDim,
							SM->GetBoundingBox().GetSize().GetMax());
					}
				}
			}
		}

		UE_LOG(LogRoadProceduralGen, Log, TEXT("静态网格厘米尺度校准完成，本次修复 %d 个模型资产。"), ScaledMeshCount);
	}

	void EnsureKitMaterialUsageFlagsAndSave(TConstArrayView<const TCHAR*> MeshDirs, TArray<FString>& OutErrors)
	{
		FAssetRegistryModule& ARM = FModuleManager::LoadModuleChecked<FAssetRegistryModule>(TEXT("AssetRegistry"));
		int32 FixedMatCount = 0;

		for (const TCHAR* DirPath : MeshDirs)
		{
			TArray<FAssetData> Assets;
			ARM.Get().GetAssetsByPath(FName(DirPath), Assets, false);
			for (const FAssetData& AD : Assets)
			{
				if (AD.AssetClassPath.GetAssetName() != FName(TEXT("Material")))
				{
					continue;
				}
				UMaterial* Mat = Cast<UMaterial>(AD.GetAsset());
				if (!Mat)
				{
					continue;
				}
				if (!Mat->bUsedWithInstancedStaticMeshes || !Mat->bUsedWithSplineMeshes || !Mat->bUsedWithStaticLighting)
				{
					Mat->Modify();
					Mat->bUsedWithInstancedStaticMeshes = true;
					Mat->bUsedWithSplineMeshes = true;
					Mat->bUsedWithStaticLighting = true;
					FString SaveErr;
					if (!CompileAndSaveMaterial(Mat, SaveErr))
					{
						OutErrors.Add(SaveErr);
					}
					else
					{
						++FixedMatCount;
					}
				}
			}
		}

		UE_LOG(LogRoadProceduralGen, Log, TEXT("套件材质 ISM/SplineMesh 标志补齐完成，本次更新 %d 个材质。"), FixedMatCount);
	}

	bool CreateOrUpdateGeneratorBlueprint(URoadProceduralStyleDataAsset* StyleDA, FString& OutError)
	{
		if (!StyleDA)
		{
			OutError = TEXT("CreateOrUpdateGeneratorBlueprint: StyleDA 为空");
			return false;
		}

		const FString BPPackagePath = FString::Printf(TEXT("%s/BP_RoadProceduralGenerator"), RoadProceduralBasePath);
		UBlueprint* BP = LoadObject<UBlueprint>(nullptr, *(BPPackagePath + TEXT(".BP_RoadProceduralGenerator")));
		if (!BP)
		{
			UPackage* Pkg = CreatePackage(*BPPackagePath);
			Pkg->FullyLoad();
			BP = FKismetEditorUtilities::CreateBlueprint(
				ARoadProceduralGeneratorActor::StaticClass(),
				Pkg,
				TEXT("BP_RoadProceduralGenerator"),
				BPTYPE_Normal,
				UBlueprint::StaticClass(),
				UBlueprintGeneratedClass::StaticClass());
		}

		if (!BP)
		{
			OutError = TEXT("无法创建或加载 BP_RoadProceduralGenerator");
			return false;
		}

		if (BP->GeneratedClass)
		{
			if (ARoadProceduralGeneratorActor* CDO = Cast<ARoadProceduralGeneratorActor>(BP->GeneratedClass->GetDefaultObject()))
			{
				CDO->StyleDataAsset = StyleDA;
				CDO->bPreviewInEditor = true;
				CDO->bEnableRoadsideDistrict = true;
				CDO->bRebuildOnBeginPlay = true;
			}
		}

		FKismetEditorUtilities::CompileBlueprint(BP);
		BP->MarkPackageDirty();
		FAssetRegistryModule::AssetCreated(BP);
		return SaveGeneratedPackage(BP, OutError);
	}

	UMaterial* BuildAtlasPerInstanceMasterMaterial(UTexture2D* DefaultAtlasTex, FString& OutError)
	{
		UMaterial* Mat = CreateOrResetMaterialAsset(RoadProceduralMatPath, TEXT("M_Atlas_PerInstance"));
		Mat->BlendMode = BLEND_Masked;
		Mat->OpacityMaskClipValue = 0.333f;
		Mat->bUsedWithInstancedStaticMeshes = true;
		Mat->bUsedWithStaticLighting = true;

		auto* TexCoord = AddMatExpr<UMaterialExpressionTextureCoordinate>(Mat, -1100, -180);
		UClass* PerInstScalarClass = StaticLoadClass(UMaterialExpression::StaticClass(), nullptr, TEXT("/Script/Engine.MaterialExpressionPerInstanceCustomData"));
		UClass* PerInstVec3Class = StaticLoadClass(UMaterialExpression::StaticClass(), nullptr, TEXT("/Script/Engine.MaterialExpressionPerInstanceCustomData3Vector"));

		UMaterialExpression* PicIndex = NewObject<UMaterialExpression>(Mat, PerInstScalarClass);
		PicIndex->MaterialExpressionEditorX = -1100;
		PicIndex->MaterialExpressionEditorY = -40;
		if (FProperty* Prop = PerInstScalarClass->FindPropertyByName(TEXT("DataIndex")))
		{
			CastFieldChecked<FNumericProperty>(Prop)->SetIntPropertyValue(Prop->ContainerPtrToValuePtr<void>(PicIndex), static_cast<uint64>(0));
		}
		if (FProperty* Prop = PerInstScalarClass->FindPropertyByName(TEXT("ConstDefaultValue")))
		{
			CastFieldChecked<FFloatProperty>(Prop)->SetFloatingPointPropertyValue(Prop->ContainerPtrToValuePtr<void>(PicIndex), 0.0);
		}
		Mat->GetExpressionCollection().AddExpression(PicIndex);

		UMaterialExpression* PicTint = NewObject<UMaterialExpression>(Mat, PerInstVec3Class);
		PicTint->MaterialExpressionEditorX = -700;
		PicTint->MaterialExpressionEditorY = 260;
		if (FProperty* Prop = PerInstVec3Class->FindPropertyByName(TEXT("DataIndex")))
		{
			CastFieldChecked<FNumericProperty>(Prop)->SetIntPropertyValue(Prop->ContainerPtrToValuePtr<void>(PicTint), static_cast<uint64>(1));
		}
		if (FStructProperty* StructProp = CastField<FStructProperty>(PerInstVec3Class->FindPropertyByName(TEXT("ConstDefaultValue"))))
		{
			FLinearColor* ColorPtr = StructProp->ContainerPtrToValuePtr<FLinearColor>(PicTint);
			*ColorPtr = FLinearColor::White;
		}
		Mat->GetExpressionCollection().AddExpression(PicTint);

		auto* ColsParam = AddMatExpr<UMaterialExpressionScalarParameter>(Mat, -1100, 80);
		ColsParam->ParameterName = TEXT("AtlasCols");
		ColsParam->Group = TEXT("Atlas");
		ColsParam->DefaultValue = 4.0f;

		auto* RowsParam = AddMatExpr<UMaterialExpressionScalarParameter>(Mat, -1100, 160);
		RowsParam->ParameterName = TEXT("AtlasRows");
		RowsParam->Group = TEXT("Atlas");
		RowsParam->DefaultValue = 4.0f;

		auto* EmissiveParam = AddMatExpr<UMaterialExpressionScalarParameter>(Mat, -700, 420);
		EmissiveParam->ParameterName = TEXT("EmissiveStrength");
		EmissiveParam->Group = TEXT("Atlas");
		EmissiveParam->DefaultValue = 0.0f;

		auto* ForceOpaqueParam = AddMatExpr<UMaterialExpressionScalarParameter>(Mat, -700, 500);
		ForceOpaqueParam->ParameterName = TEXT("ForceOpaque");
		ForceOpaqueParam->Group = TEXT("Atlas");
		ForceOpaqueParam->DefaultValue = 0.0f;

		auto* AtlasUVNode = AddMatExpr<UMaterialExpressionCustom>(Mat, -820, -40);
		AtlasUVNode->Description = TEXT("AtlasSubTileUV");
		AtlasUVNode->OutputType = CMOT_Float2;
		RebuildCustomOutputsLocal(AtlasUVNode);

		auto AddUVInput = [AtlasUVNode](const TCHAR* Name, UMaterialExpression* SrcExpr)
		{
			FCustomInput& In = AtlasUVNode->Inputs.AddDefaulted_GetRef();
			In.InputName = Name;
			In.Input.Connect(0, SrcExpr);
		};
		AddUVInput(TEXT("UV"), TexCoord);
		AddUVInput(TEXT("AtlasIdx"), PicIndex);
		AddUVInput(TEXT("Cols"), ColsParam);
		AddUVInput(TEXT("Rows"), RowsParam);

		AtlasUVNode->Code = TEXT(
			"float c = max(1.0, round(Cols));\n"
			"float r = max(1.0, round(Rows));\n"
			"float idx = max(0.0, floor(AtlasIdx + 0.5));\n"
			"float col = fmod(idx, c);\n"
			"float row = floor(idx / c);\n"
			"return (float2(col, row) + UV) / float2(c, r);"
		);

		auto* AtlasSample = AddMatExpr<UMaterialExpressionTextureSampleParameter2D>(Mat, -540, -60);
		AtlasSample->ParameterName = TEXT("AtlasTexture");
		AtlasSample->Group = TEXT("Atlas");
		AtlasSample->Texture = DefaultAtlasTex;
		AtlasSample->SamplerType = UMaterialExpressionTextureBase::GetSamplerTypeForTexture(DefaultAtlasTex);
		AtlasSample->Coordinates.Connect(0, AtlasUVNode);

		auto* FinalBlendNode = AddMatExpr<UMaterialExpressionCustom>(Mat, -220, 60);
		FinalBlendNode->Description = TEXT("AtlasTintEmissiveMask");
		FinalBlendNode->OutputType = CMOT_Float3;
		FCustomOutput& OpacityOut = FinalBlendNode->AdditionalOutputs.AddDefaulted_GetRef();
		OpacityOut.OutputName = TEXT("OutOpacityMask");
		OpacityOut.OutputType = CMOT_Float1;
		FCustomOutput& EmissiveOut = FinalBlendNode->AdditionalOutputs.AddDefaulted_GetRef();
		EmissiveOut.OutputName = TEXT("OutEmissive");
		EmissiveOut.OutputType = CMOT_Float3;
		RebuildCustomOutputsLocal(FinalBlendNode);

		auto AddOutInput = [FinalBlendNode](const TCHAR* Name, UMaterialExpression* SrcExpr, int32 OutIdx = 0)
		{
			FCustomInput& In = FinalBlendNode->Inputs.AddDefaulted_GetRef();
			In.InputName = Name;
			In.Input.Connect(OutIdx, SrcExpr);
		};
		AddOutInput(TEXT("SampleRGB"), AtlasSample, 0);
		AddOutInput(TEXT("SampleA"), AtlasSample, 4);
		AddOutInput(TEXT("TintRGB"), PicTint, 0);
		AddOutInput(TEXT("EmissiveStr"), EmissiveParam, 0);
		AddOutInput(TEXT("ForceOpaque"), ForceOpaqueParam, 0);

		FinalBlendNode->Code = TEXT(
			"float3 tinted = SampleRGB * TintRGB;\n"
			"OutOpacityMask = max(SampleA, ForceOpaque);\n"
			"OutEmissive = tinted * max(0.0, EmissiveStr);\n"
			"return tinted;"
		);

		auto* RoughConst = AddMatExpr<UMaterialExpressionConstant>(Mat, -220, 260);
		RoughConst->R = 0.55f;

		UMaterialEditorOnlyData* EditorData = Mat->GetEditorOnlyData();
		EditorData->BaseColor.Connect(0, FinalBlendNode);
		EditorData->OpacityMask.Connect(1, FinalBlendNode);
		EditorData->EmissiveColor.Connect(2, FinalBlendNode);
		EditorData->Roughness.Connect(0, RoughConst);

		return CompileAndSaveMaterial(Mat, OutError) ? Mat : nullptr;
	}

	UMaterialInstanceConstant* CreateAtlasMIC(
		UMaterial* ParentMat,
		const FString& InstanceName,
		UTexture2D* AtlasTex,
		const float Cols,
		const float Rows,
		const float ForceOpaque,
		const float EmissiveStrength,
		FString& OutError)
	{
		if (!ParentMat || !AtlasTex)
		{
			OutError = FString::Printf(TEXT("CreateAtlasMIC 参数为空: %s"), *InstanceName);
			return nullptr;
		}

		const FString PackagePath = FString::Printf(TEXT("%s/%s"), RoadProceduralMatPath, *InstanceName);
		UPackage* Pkg = CreatePackage(*PackagePath);
		Pkg->FullyLoad();

		UMaterialInstanceConstantFactoryNew* Factory = NewObject<UMaterialInstanceConstantFactoryNew>();
		Factory->InitialParent = ParentMat;

		UMaterialInstanceConstant* MIC = Cast<UMaterialInstanceConstant>(Factory->FactoryCreateNew(
			UMaterialInstanceConstant::StaticClass(),
			Pkg,
			FName(*InstanceName),
			RF_Public | RF_Standalone,
			nullptr,
			GWarn));

		MIC->SetParentEditorOnly(ParentMat);
		MIC->SetTextureParameterValueEditorOnly(FMaterialParameterInfo(TEXT("AtlasTexture")), AtlasTex);
		MIC->SetScalarParameterValueEditorOnly(FMaterialParameterInfo(TEXT("AtlasCols")), Cols);
		MIC->SetScalarParameterValueEditorOnly(FMaterialParameterInfo(TEXT("AtlasRows")), Rows);
		MIC->SetScalarParameterValueEditorOnly(FMaterialParameterInfo(TEXT("ForceOpaque")), ForceOpaque);
		MIC->SetScalarParameterValueEditorOnly(FMaterialParameterInfo(TEXT("EmissiveStrength")), EmissiveStrength);
		MIC->PostEditChange();
		MIC->MarkPackageDirty();
		FAssetRegistryModule::AssetCreated(MIC);

		return SaveGeneratedPackage(MIC, OutError) ? MIC : nullptr;
	}

	UMaterial* BuildSignalEdgeGridOverlayMaterial(FString& OutError)
	{
		UMaterial* Mat = CreateOrResetMaterialAsset(RoadProceduralMatPath, TEXT("M_Road_SignalEdgeGrid"));
		Mat->MaterialDomain = MD_Surface;
		Mat->BlendMode = BLEND_Translucent;
		Mat->SetShadingModel(MSM_Unlit);
		Mat->TwoSided = true;
		Mat->bDisableDepthTest = false;

		auto* TexCoord = AddMatExpr<UMaterialExpressionTextureCoordinate>(Mat, -720, -240);
		TexCoord->CoordinateIndex = 0;

		auto* TimeNode = AddMatExpr<UMaterialExpressionTime>(Mat, -720, -140);

		auto MakeScalarParam = [&](const TCHAR* ParamName, float DefaultVal, int32 PosY)
		{
			auto* P = AddMatExpr<UMaterialExpressionScalarParameter>(Mat, -720, PosY);
			P->ParameterName = ParamName;
			P->Group = TEXT("SignalGridOverlay");
			P->DefaultValue = DefaultVal;
			return P;
		};

		auto* CellsUParam = MakeScalarParam(TEXT("GridCellsU"), 4.0f, -40);
		auto* CellsVParam = MakeScalarParam(TEXT("GridCellsV"), 9.0f, 40);
		auto* PulseSpeedParam = MakeScalarParam(TEXT("PulseSpeed"), 3.8f, 120);
		auto* ScanSpeedParam = MakeScalarParam(TEXT("ScanSpeed"), 0.55f, 200);
		auto* OpacityScaleParam = MakeScalarParam(TEXT("OpacityScale"), 1.0f, 280);

		UMaterialExpressionCustom* CustomNode = AddMatExpr<UMaterialExpressionCustom>(Mat, -320, -40);
		CustomNode->Description = TEXT("SignalEdge_HolographicGreenGrid");
		CustomNode->OutputType = CMOT_Float3;

		FCustomOutput& OpacityOut = CustomNode->AdditionalOutputs.AddDefaulted_GetRef();
		OpacityOut.OutputName = TEXT("OutOpacity");
		OpacityOut.OutputType = CMOT_Float1;
		RebuildCustomOutputsLocal(CustomNode);

		auto AddCustomInput = [CustomNode](const TCHAR* Name, UMaterialExpression* SrcExpr, int32 OutIdx = 0)
		{
			FCustomInput& In = CustomNode->Inputs.AddDefaulted_GetRef();
			In.InputName = Name;
			In.Input.Connect(OutIdx, SrcExpr);
		};

		AddCustomInput(TEXT("UV"), TexCoord);
		AddCustomInput(TEXT("TimeSec"), TimeNode);
		AddCustomInput(TEXT("CellsU"), CellsUParam);
		AddCustomInput(TEXT("CellsV"), CellsVParam);
		AddCustomInput(TEXT("PulseSpeed"), PulseSpeedParam);
		AddCustomInput(TEXT("ScanSpeed"), ScanSpeedParam);
		AddCustomInput(TEXT("OpacityScale"), OpacityScaleParam);

		CustomNode->Code = TEXT(
			"float2 uv = saturate(UV);\n"
			"float2 gridCount = float2(max(CellsU, 1.0), max(CellsV, 1.0));\n"
			"float2 g = uv * gridCount;\n"
			"float2 cellFrac = frac(g);\n"
			"float2 distEdge = min(cellFrac, 1.0 - cellFrac);\n"
			"float2 fw = max(fwidth(g), float2(0.015, 0.015));\n"
			"float lineU = 1.0 - smoothstep(0.014, 0.014 + fw.x * 1.4, distEdge.x);\n"
			"float lineV = 1.0 - smoothstep(0.014, 0.014 + fw.y * 1.4, distEdge.y);\n"
			"float gridLine = saturate(max(lineU, lineV));\n"
			"float nodeGlow = saturate(lineU * lineV);\n"
			"float2 cid = floor(g);\n"
			"float cellRand = frac(sin(dot(cid, float2(127.1, 311.7))) * 43758.5453);\n"
			"float cellPatch = smoothstep(0.45, 0.92, cellRand) * 0.14;\n"
			"\n"
			"// 呼吸脉冲 + 沿车流向前推扫波\n"
			"float pulse = 0.62 + 0.38 * sin(TimeSec * PulseSpeed);\n"
			"float scanPos = frac(TimeSec * ScanSpeed);\n"
			"float scanDist = abs(uv.y - scanPos);\n"
			"scanDist = min(scanDist, 1.0 - scanDist);\n"
			"float scanWave = exp(-scanDist * 14.0);\n"
			"\n"
			"// 停止线前沿加粗导光条 + 两侧边线 + 上游羽化渐隐\n"
			"float frontBar = smoothstep(0.955, 0.992, uv.y);\n"
			"float sideRail = saturate((1.0 - smoothstep(0.0, 0.032, uv.x)) + (1.0 - smoothstep(0.0, 0.032, 1.0 - uv.x)));\n"
			"float tailFade = smoothstep(0.0, 0.28, uv.y);\n"
			"float edgeFade = smoothstep(0.0, 0.04, uv.x) * smoothstep(0.0, 0.04, 1.0 - uv.x);\n"
			"\n"
			"float fillAlpha = (0.12 + cellPatch + 0.14 * scanWave) * pulse * tailFade * edgeFade;\n"
			"float lineAlpha = saturate(gridLine * (0.48 + 0.38 * scanWave) + nodeGlow * 0.25 + frontBar * 0.85 + sideRail * 0.45) * tailFade;\n"
			"OutOpacity = saturate(max(fillAlpha, lineAlpha) * saturate(OpacityScale));\n"
			"\n"
			"float3 baseGreen = float3(0.04, 0.90, 0.46);\n"
			"float3 scanMint = float3(0.32, 1.00, 0.78);\n"
			"float3 col = lerp(baseGreen, scanMint, saturate(scanWave * 0.65 + nodeGlow * 0.45 + frontBar * 0.55));\n"
			"float boost = (0.85 + 0.65 * gridLine + 0.95 * scanWave + 0.80 * frontBar) * pulse;\n"
			"return col * boost;\n"
		);

		UMaterialEditorOnlyData* EditorData = Mat->GetEditorOnlyData();
		EditorData->EmissiveColor.Connect(0, CustomNode);
		EditorData->Opacity.Connect(1, CustomNode);

		return CompileAndSaveMaterial(Mat, OutError) ? Mat : nullptr;
	}

	bool IntegrateCitySampleTierAAssets(const bool bInspectOnly, FString& OutError)
	{
		FAssetRegistryModule& ARM = FModuleManager::LoadModuleChecked<FAssetRegistryModule>(TEXT("AssetRegistry"));

		const TCHAR* TierADirs[] = {
			TEXT("/Game/Prop/Kit_bench_RR"),
			TEXT("/Game/Prop/Kit_Trashcan_A"),
			TEXT("/Game/Prop/Kit_TreeBase_A"),
			TEXT("/Game/Prop/Kit_Tree_Alder"),
			TEXT("/Game/Prop/Kit_Tree_Maple_Sugar"),
			TEXT("/Game/Road/Kit_Small_Curb_A")
		};

		// 1. 扫描所有迁入的 A 级 StaticMesh，输出精确包围盒/原点/材质槽，并收集全部底层 UMaterial 与 UTexture2D
		TSet<UMaterial*> CollectedBaseMaterials;
		TSet<UTexture2D*> CollectedTextures;
		int32 LoadedMeshCount = 0;

		auto CollectMaterialAndTextures = [&](UMaterialInterface* MatIface)
		{
			if (!MatIface)
			{
				return;
			}
			if (UMaterial* BaseMat = MatIface->GetMaterial())
			{
				CollectedBaseMaterials.Add(BaseMat);
			}
			TArray<UTexture*> UsedTextures;
			MatIface->GetUsedTextures(UsedTextures, EMaterialQualityLevel::Num, true, GMaxRHIFeatureLevel, true);
			for (UTexture* Tex : UsedTextures)
			{
				if (UTexture2D* Tex2D = Cast<UTexture2D>(Tex))
				{
					CollectedTextures.Add(Tex2D);
				}
			}
		};

		for (const TCHAR* DirPath : TierADirs)
		{
			TArray<FAssetData> Assets;
			ARM.Get().GetAssetsByPath(FName(DirPath), Assets, true);
			for (const FAssetData& AD : Assets)
			{
				const FName ClsName = AD.AssetClassPath.GetAssetName();
				if (ClsName == FName(TEXT("StaticMesh")))
				{
					if (UStaticMesh* SM = Cast<UStaticMesh>(AD.GetAsset()))
					{
						++LoadedMeshCount;
						const FBox Box = SM->GetBoundingBox();
						const FVector Size = Box.GetSize();
						TArray<FString> SlotInfo;
						for (const FStaticMaterial& MatSlot : SM->GetStaticMaterials())
						{
							CollectMaterialAndTextures(MatSlot.MaterialInterface);
							SlotInfo.Add(FString::Printf(TEXT("%s(%s)"),
								*MatSlot.MaterialSlotName.ToString(),
								MatSlot.MaterialInterface ? *MatSlot.MaterialInterface->GetName() : TEXT("NULL")));
						}
						UE_LOG(LogRoadProceduralGen, Log,
							TEXT("[TIER_A MESH] %-34s | Size=(%6.1f, %6.1f, %6.1f) MinZ=%6.1f MaxZ=%6.1f | Nanite=%d | Mats=%d [%s]"),
							*SM->GetName(),
							Size.X, Size.Y, Size.Z,
							Box.Min.Z, Box.Max.Z,
							SM->NaniteSettings.bEnabled ? 1 : 0,
							SlotInfo.Num(),
							*FString::Join(SlotInfo, TEXT(", ")));
					}
				}
				else if (ClsName == FName(TEXT("Material")) || ClsName == FName(TEXT("MaterialInstanceConstant")))
				{
					if (UMaterialInterface* MI = Cast<UMaterialInterface>(AD.GetAsset()))
					{
						CollectMaterialAndTextures(MI);
					}
				}
				else if (ClsName == FName(TEXT("Texture2D")))
				{
					if (UTexture2D* Tex2D = Cast<UTexture2D>(AD.GetAsset()))
					{
						CollectedTextures.Add(Tex2D);
					}
				}
			}
		}

		// 对比输出既有 Blender2UE 基准网格尺寸，方便确认尺寸/轴向对齐
		const TCHAR* BaselineMeshPaths[] = {
			TEXT("/Game/Blender2UE/StreetPropsAndFoliageKit/Meshes/SM_Prop_Bench.SM_Prop_Bench"),
			TEXT("/Game/Blender2UE/StreetPropsAndFoliageKit/Meshes/SM_Prop_TrashBin.SM_Prop_TrashBin"),
			TEXT("/Game/Blender2UE/StreetPropsAndFoliageKit/Meshes/SM_Foliage_StreetTree_Round.SM_Foliage_StreetTree_Round"),
			TEXT("/Game/Blender2UE/RoadKit/Meshes/SM_Road_Curb_1m.SM_Road_Curb_1m"),
			TEXT("/Game/Blender2UE/RoadKit/Meshes/SM_Road_Sidewalk_1m.SM_Road_Sidewalk_1m")
		};
		for (const TCHAR* Path : BaselineMeshPaths)
		{
			if (UStaticMesh* BaseSM = LoadObject<UStaticMesh>(nullptr, Path))
			{
				const FBox Box = BaseSM->GetBoundingBox();
				const FVector Size = Box.GetSize();
				UE_LOG(LogRoadProceduralGen, Log,
					TEXT("[BASELINE MESH] %-32s | Size=(%6.1f, %6.1f, %6.1f) Min=(%5.1f,%5.1f,%5.1f) Max=(%5.1f,%5.1f,%5.1f)"),
					*BaseSM->GetName(),
					Size.X, Size.Y, Size.Z,
					Box.Min.X, Box.Min.Y, Box.Min.Z,
					Box.Max.X, Box.Max.Y, Box.Max.Z);
			}
		}

		if (LoadedMeshCount == 0)
		{
			OutError = TEXT("未找到任何已迁移的 CitySample A 级静态网格资产，请先运行迁移脚本。");
			return false;
		}

		if (bInspectOnly)
		{
			UE_LOG(LogRoadProceduralGen, Log, TEXT("[TIER_A INSPECT] 扫描完成：Mesh=%d, BaseMat=%d, Tex=%d"),
				LoadedMeshCount, CollectedBaseMaterials.Num(), CollectedTextures.Num());
			return true;
		}

		// 2. 为全部底层 UMaterial 补齐 ISM / SplineMesh / StaticLighting 标志，防止 ISM 渲染退化为默认灰格材质
		int32 UpdatedMatCount = 0;
		for (UMaterial* BaseMat : CollectedBaseMaterials)
		{
			if (!BaseMat || BaseMat->GetOutermost()->GetName().StartsWith(TEXT("/Engine/")))
			{
				continue;
			}
			if (!BaseMat->bUsedWithInstancedStaticMeshes || !BaseMat->bUsedWithSplineMeshes || !BaseMat->bUsedWithStaticLighting)
			{
				BaseMat->Modify();
				BaseMat->bUsedWithInstancedStaticMeshes = true;
				BaseMat->bUsedWithSplineMeshes = true;
				BaseMat->bUsedWithStaticLighting = true;
				FString SaveErr;
				if (!CompileAndSaveMaterial(BaseMat, SaveErr))
				{
					UE_LOG(LogRoadProceduralGen, Warning, TEXT("[TIER_A MAT WARN] %s: %s"), *BaseMat->GetName(), *SaveErr);
				}
				else
				{
					++UpdatedMatCount;
				}
			}
		}

		// 3. 将 > 2048px 的超大 CitySample 贴图通过 LODBias 收敛至 <= 2K（遵守显存控制红线）
		int32 ConvergedTexCount = 0;
		for (UTexture2D* Tex : CollectedTextures)
		{
			if (!Tex || Tex->GetOutermost()->GetName().StartsWith(TEXT("/Engine/")))
			{
				continue;
			}
			const int32 MaxDim = FMath::Max(Tex->Source.GetSizeX(), Tex->Source.GetSizeY());
			int32 DesiredBias = 0;
			int32 Dim = MaxDim;
			while (Dim > 2048)
			{
				Dim >>= 1;
				++DesiredBias;
			}
			const bool bIsRoadAsphaltTex = Tex->GetPathName().Contains(TEXT("/Asphalt_Dried01_"));
			const bool bNeedDisableVT = bIsRoadAsphaltTex && Tex->VirtualTextureStreaming;
			const bool bNeedBias = (DesiredBias > 0 && Tex->LODBias < DesiredBias);
			if (bNeedBias || bNeedDisableVT)
			{
				Tex->Modify();
				if (bNeedBias)
				{
					Tex->LODBias = DesiredBias;
				}
				if (bNeedDisableVT)
				{
					// 关闭道路沥青贴图的 VT 流送：在 2K 约束下启用完整硬件各向异性过滤，避免 3/4 斜视角模糊与切镜头流送糊块
					Tex->VirtualTextureStreaming = false;
				}
				Tex->PostEditChange();
				Tex->MarkPackageDirty();
				FString SaveErr;
				if (SaveGeneratedPackage(Tex, SaveErr))
				{
					++ConvergedTexCount;
				}
			}
		}

		// 4. 绑定至 DA_RoadProceduralStyle_CN
		const FString DAPath = FString::Printf(TEXT("%s/DA_RoadProceduralStyle_CN.DA_RoadProceduralStyle_CN"), RoadProceduralBasePath);
		URoadProceduralStyleDataAsset* StyleDA = LoadObject<URoadProceduralStyleDataAsset>(nullptr, *DAPath);
		if (!StyleDA)
		{
			OutError = FString::Printf(TEXT("无法加载 DA_RoadProceduralStyle_CN: %s"), *DAPath);
			return false;
		}

		UStaticMesh* BenchMesh = LoadObject<UStaticMesh>(nullptr, TEXT("/Game/Prop/Kit_bench_RR/mesh/SM_street_bench.SM_street_bench"));
		if (!BenchMesh)
		{
			BenchMesh = LoadObject<UStaticMesh>(nullptr, TEXT("/Game/Prop/Kit_bench_RR/mesh/SM_park_bench_N01.SM_park_bench_N01"));
		}
		UStaticMesh* TrashMesh = LoadObject<UStaticMesh>(nullptr, TEXT("/Game/Prop/Kit_Trashcan_A/Mesh/SM_Trashcan_A_01.SM_Trashcan_A_01"));
		UStaticMesh* TreeBaseMesh = LoadObject<UStaticMesh>(nullptr, TEXT("/Game/Prop/Kit_TreeBase_A/Mesh/SM_TreeBase_SquareGrill_A.SM_TreeBase_SquareGrill_A"));
		UStaticMesh* TreePrimaryMesh = LoadObject<UStaticMesh>(nullptr, TEXT("/Game/Prop/Kit_Tree_Maple_Sugar/Mesh/Tree_Maple_A.Tree_Maple_A"));
		UStaticMesh* TreeSecondaryMesh = LoadObject<UStaticMesh>(nullptr, TEXT("/Game/Prop/Kit_Tree_Alder/Mesh/Tree_Alder_A.Tree_Alder_A"));

		if (!BenchMesh || !TrashMesh || !TreeBaseMesh || !TreePrimaryMesh || !TreeSecondaryMesh)
		{
			OutError = FString::Printf(TEXT("关键 A 级资产加载失败: Bench=%d Trash=%d TreeBase=%d TreePrimary=%d TreeSecondary=%d"),
				BenchMesh != nullptr, TrashMesh != nullptr, TreeBaseMesh != nullptr,
				TreePrimaryMesh != nullptr, TreeSecondaryMesh != nullptr);
			return false;
		}

		StyleDA->Modify();
		StyleDA->RoadsideDistrict.Prop_Bench = BenchMesh;
		StyleDA->RoadsideDistrict.Prop_TrashBin = TrashMesh;
		StyleDA->RoadsideDistrict.Prop_TreeBase = TreeBaseMesh;
		StyleDA->RoadsideDistrict.Foliage_StreetTree_Round = TreePrimaryMesh;
		StyleDA->RoadsideDistrict.Foliage_StreetTree_Secondary = TreeSecondaryMesh;

		// 评估 Kit_Small_Curb_A 直线段是否与 1m 样条路缘石轴向/截面兼容（仅当 X 为纵向且截面 <= 45cm x 30cm 时替换，否则保留原 SM_Road_Curb_1m 避免样条拉伸变形）
		if (UStaticMesh* CurbStraight = LoadObject<UStaticMesh>(nullptr, TEXT("/Game/Road/Kit_Small_Curb_A/Mesh/SM_Small_Curb_A_Straight_01.SM_Small_Curb_A_Straight_01")))
		{
			const FBox CurbBox = CurbStraight->GetBoundingBox();
			const FVector CurbSize = CurbBox.GetSize();
			const bool bSplineCurbCompatible = CurbBox.IsValid
				&& CurbSize.X >= 50.0 && CurbSize.X > CurbSize.Y * 1.5
				&& CurbSize.Y <= 45.0 && CurbSize.Z <= 30.0
				&& FMath::Abs(CurbBox.Min.Z) <= 5.0;
			UE_LOG(LogRoadProceduralGen, Log,
				TEXT("[TIER_A CURB CHECK] SM_Small_Curb_A_Straight_01 Size=(%.1f, %.1f, %.1f) MinZ=%.1f -> SplineCompatible=%d"),
				CurbSize.X, CurbSize.Y, CurbSize.Z, CurbBox.Min.Z, bSplineCurbCompatible ? 1 : 0);
			if (bSplineCurbCompatible)
			{
				StyleDA->BaseMesh.Curb_1m = CurbStraight;
			}
		}

		StyleDA->PostEditChange();
		StyleDA->MarkPackageDirty();
		if (!SaveGeneratedPackage(StyleDA, OutError))
		{
			return false;
		}

		UE_LOG(LogRoadProceduralGen, Log,
			TEXT("=== IntegrateCitySampleTierA 完成：Mesh=%d | ISM材质更新=%d | >2K贴图收敛=%d | DA_RoadProceduralStyle_CN 已保存 ==="),
			LoadedMeshCount, UpdatedMatCount, ConvergedTexCount);
		return true;
	}

	bool UpgradeRoadAsphaltAndStreetLamp(FString& OutError)
	{
		FAssetRegistryModule& ARM = FModuleManager::LoadModuleChecked<FAssetRegistryModule>(TEXT("AssetRegistry"));

		TSet<UMaterial*> CollectedBaseMaterials;
		TSet<UTexture2D*> CollectedTextures;

		auto CollectMaterialAndTextures = [&](UMaterialInterface* MatIface)
		{
			if (!MatIface) return;
			if (UMaterial* BaseMat = MatIface->GetMaterial())
			{
				CollectedBaseMaterials.Add(BaseMat);
			}
			TArray<UTexture*> UsedTextures;
			MatIface->GetUsedTextures(UsedTextures, EMaterialQualityLevel::Num, true, GMaxRHIFeatureLevel, true);
			for (UTexture* Tex : UsedTextures)
			{
				if (UTexture2D* Tex2D = Cast<UTexture2D>(Tex))
				{
					CollectedTextures.Add(Tex2D);
				}
			}
		};

		// 1. 收集并收敛 Megascans 沥青贴图与 3 套 CitySample 路灯资产（C/D/E）
		const TCHAR* ScanDirs[] = {
			TEXT("/Game/Megascans/Surfaces/Asphalt_Dried01_2x2"),
			TEXT("/Game/Prop/Kit_StreetLamp_C"),
			TEXT("/Game/Prop/Kit_StreetLamp_D"),
			TEXT("/Game/Prop/Kit_StreetLamp_E")
		};
		for (const TCHAR* DirPath : ScanDirs)
		{
			TArray<FAssetData> Assets;
			ARM.Get().GetAssetsByPath(FName(DirPath), Assets, true);
			for (const FAssetData& AD : Assets)
			{
				const FName ClsName = AD.AssetClassPath.GetAssetName();
				if (ClsName == FName(TEXT("StaticMesh")))
				{
					if (UStaticMesh* SM = Cast<UStaticMesh>(AD.GetAsset()))
					{
						const FBox Box = SM->GetBoundingBox();
						const FVector Size = Box.GetSize();
						const FVector Center = Box.GetCenter();
						TArray<FString> SlotInfo;
						for (const FStaticMaterial& Slot : SM->GetStaticMaterials())
						{
							CollectMaterialAndTextures(Slot.MaterialInterface);
							SlotInfo.Add(FString::Printf(TEXT("%s(%s)"),
								*Slot.MaterialSlotName.ToString(),
								Slot.MaterialInterface ? *Slot.MaterialInterface->GetName() : TEXT("NULL")));
						}
						UE_LOG(LogRoadProceduralGen, Log,
							TEXT("[LAMP MESH] %-24s | Size=(%6.1f,%6.1f,%6.1f) Center=(%5.1f,%5.1f,%5.1f) MinZ=%5.1f | Nanite=%d | Mats=%d [%s]"),
							*SM->GetName(), Size.X, Size.Y, Size.Z, Center.X, Center.Y, Center.Z, Box.Min.Z,
							SM->NaniteSettings.bEnabled ? 1 : 0, SlotInfo.Num(), *FString::Join(SlotInfo, TEXT(", ")));
					}
				}
				else if (ClsName == FName(TEXT("Material")) || ClsName == FName(TEXT("MaterialInstanceConstant")))
				{
					CollectMaterialAndTextures(Cast<UMaterialInterface>(AD.GetAsset()));
				}
				else if (ClsName == FName(TEXT("Texture2D")))
				{
					if (UTexture2D* Tex2D = Cast<UTexture2D>(AD.GetAsset()))
					{
						CollectedTextures.Add(Tex2D);
					}
				}
			}
		}

		if (UStaticMesh* OldLamp = LoadObject<UStaticMesh>(nullptr, TEXT("/Game/Blender2UE/StreetPropsAndFoliageKit/Meshes/SM_Prop_StreetLamp_Single.SM_Prop_StreetLamp_Single")))
		{
			const FBox Box = OldLamp->GetBoundingBox();
			const FVector Size = Box.GetSize();
			const FVector Center = Box.GetCenter();
			UE_LOG(LogRoadProceduralGen, Log,
				TEXT("[BASELINE LAMP] %-20s | Size=(%6.1f,%6.1f,%6.1f) Center=(%5.1f,%5.1f,%5.1f) MinZ=%5.1f"),
				*OldLamp->GetName(), Size.X, Size.Y, Size.Z, Center.X, Center.Y, Center.Z, Box.Min.Z);
		}

		int32 UpdatedMatCount = 0;
		for (UMaterial* BaseMat : CollectedBaseMaterials)
		{
			if (!BaseMat || BaseMat->GetOutermost()->GetName().StartsWith(TEXT("/Engine/")))
			{
				continue;
			}
			if (!BaseMat->bUsedWithInstancedStaticMeshes || !BaseMat->bUsedWithSplineMeshes || !BaseMat->bUsedWithStaticLighting)
			{
				BaseMat->Modify();
				BaseMat->bUsedWithInstancedStaticMeshes = true;
				BaseMat->bUsedWithSplineMeshes = true;
				BaseMat->bUsedWithStaticLighting = true;
				FString SaveErr;
				if (CompileAndSaveMaterial(BaseMat, SaveErr))
				{
					++UpdatedMatCount;
				}
				else
				{
					UE_LOG(LogRoadProceduralGen, Warning, TEXT("[LAMP MAT WARN] %s: %s"), *BaseMat->GetName(), *SaveErr);
				}
			}
		}

		int32 ConvergedTexCount = 0;
		for (UTexture2D* Tex : CollectedTextures)
		{
			if (!Tex || Tex->GetOutermost()->GetName().StartsWith(TEXT("/Engine/")))
			{
				continue;
			}
			const int32 MaxDim = FMath::Max(Tex->Source.GetSizeX(), Tex->Source.GetSizeY());
			int32 DesiredBias = 0;
			int32 Dim = MaxDim;
			while (Dim > 2048)
			{
				Dim >>= 1;
				++DesiredBias;
			}
			const bool bIsRoadAsphaltTex = Tex->GetPathName().Contains(TEXT("/Asphalt_Dried01_"));
			const bool bNeedDisableVT = bIsRoadAsphaltTex && Tex->VirtualTextureStreaming;
			const bool bNeedBias = (DesiredBias > 0 && Tex->LODBias < DesiredBias);
			if (bNeedBias || bNeedDisableVT)
			{
				Tex->Modify();
				if (bNeedBias)
				{
					Tex->LODBias = DesiredBias;
				}
				if (bNeedDisableVT)
				{
					// 关闭道路沥青贴图的 VT 流送：在 2K 约束下启用完整硬件各向异性过滤，避免 3/4 斜视角模糊与切镜头流送糊块
					Tex->VirtualTextureStreaming = false;
				}
				Tex->PostEditChange();
				Tex->MarkPackageDirty();
				FString SaveErr;
				if (SaveGeneratedPackage(Tex, SaveErr))
				{
					++ConvergedTexCount;
				}
			}
		}

		// 2. 重建接入 CitySample Megascans PBR 贴图的 M_Road_Asphalt_Param 与 M_Road_Intersection_Asphalt（完整保留 16 槽位 CPD 动态标线）
		TArray<FString> MatErrors;
		UStaticMesh* SMAsphalt = LoadRequiredAsset<UStaticMesh>(TEXT("/Game/Blender2UE/RoadKit/Meshes/SM_Road_AsphaltStrip_1m.SM_Road_AsphaltStrip_1m"), MatErrors);
		UTexture2D* TexMicroDetail = LoadRequiredAsset<UTexture2D>(TEXT("/Game/Blender2UE/TexturePacks/CoreAtlases/T_Asphalt_MicroDetail.T_Asphalt_MicroDetail"), MatErrors);
		if (!MatErrors.IsEmpty() || !SMAsphalt || !TexMicroDetail)
		{
			OutError = FString::Join(MatErrors, TEXT(" | "));
			return false;
		}
		const bool bInvertV = FRoadMarkingCPDDriver::DetectAsphaltStripInvertV(SMAsphalt);
		UMaterial* MatAsphaltParam = BuildAsphaltSDFMasterMaterial(TexMicroDetail, bInvertV, OutError);
		if (!MatAsphaltParam)
		{
			return false;
		}
		UMaterial* MatIntersection = BuildIntersectionAsphaltMaterial(TexMicroDetail, OutError);
		if (!MatIntersection)
		{
			return false;
		}
		CreateSurfaceModeMIC(MatAsphaltParam, TEXT("MI_Road_Concrete_Param"), 1.0f, OutError);
		CreateSurfaceModeMIC(MatIntersection, TEXT("MI_Road_Intersection_Concrete"), 1.0f, OutError);

		// 3. 绑定写实路灯与新沥青母材质至 DA_RoadProceduralStyle_CN
		const FString DAPath = FString::Printf(TEXT("%s/DA_RoadProceduralStyle_CN.DA_RoadProceduralStyle_CN"), RoadProceduralBasePath);
		URoadProceduralStyleDataAsset* StyleDA = LoadObject<URoadProceduralStyleDataAsset>(nullptr, *DAPath);
		if (!StyleDA)
		{
			OutError = FString::Printf(TEXT("无法加载 DA_RoadProceduralStyle_CN: %s"), *DAPath);
			return false;
		}

		UStaticMesh* SelectedLamp = LoadObject<UStaticMesh>(nullptr, TEXT("/Game/Prop/Kit_StreetLamp_D/Mesh/SM_StreetLamp_D.SM_StreetLamp_D"));
		if (!SelectedLamp)
		{
			SelectedLamp = LoadObject<UStaticMesh>(nullptr, TEXT("/Game/Prop/Kit_StreetLamp_C/Mesh/streetLampC.streetLampC"));
		}
		if (!SelectedLamp)
		{
			SelectedLamp = LoadObject<UStaticMesh>(nullptr, TEXT("/Game/Prop/Kit_StreetLamp_E/Mesh/streetLamp_E.streetLamp_E"));
		}
		if (!SelectedLamp)
		{
			OutError = TEXT("未能加载任何已迁移的 CitySample 路灯网格 (Kit_StreetLamp_C/D/E)");
			return false;
		}

		StyleDA->Modify();
		StyleDA->BaseMesh.AsphaltMarkingMaterial = MatAsphaltParam;
		StyleDA->BaseMesh.IntersectionAsphaltMaterial = MatIntersection;
		StyleDA->RoadsideDistrict.Prop_StreetLamp_Single = SelectedLamp;
		StyleDA->PostEditChange();
		StyleDA->MarkPackageDirty();
		if (!SaveGeneratedPackage(StyleDA, OutError))
		{
			return false;
		}

		UE_LOG(LogRoadProceduralGen, Log,
			TEXT("=== UpgradeRoadAsphaltAndStreetLamp 完成：Lamp=%s | ISM材质更新=%d | >2K贴图收敛=%d | M_Road_Asphalt_Param/Intersection 已升级并保存 ==="),
			*SelectedLamp->GetName(), UpdatedMatCount, ConvergedTexCount);
		return true;
	}

	FVector MeasureHorizontalFacadeNormal(const UStaticMesh* SM)
	{
		if (!SM)
		{
			return FVector(0.0f, 1.0f, 0.0f);
		}
		FVector SumNormal = FVector::ZeroVector;
		if (const FStaticMeshRenderData* RD = SM->GetRenderData())
		{
			if (RD->LODResources.Num() > 0)
			{
				const FStaticMeshVertexBuffer& VB = RD->LODResources[0].VertexBuffers.StaticMeshVertexBuffer;
				const uint32 NumVerts = VB.GetNumVertices();
				const uint32 Step = FMath::Max<uint32>(1u, NumVerts / 4096u);
				for (uint32 v = 0; v < NumVerts; v += Step)
				{
					const FVector3f N = VB.VertexTangentZ(v);
					if (FMath::Abs(N.Z) < 0.45f)
					{
						SumNormal += FVector(N.X, N.Y, 0.0f);
					}
				}
			}
		}
		if (!SumNormal.IsNearlyZero())
		{
			SumNormal.Normalize();
		}
		return SumNormal;
	}

	bool PopulatePBRSidewalkOrPlazaMaterial(
		UMaterial* Mat,
		UTexture2D* AlbedoTex,
		UTexture2D* NormalTex,
		UTexture2D* AOTex,
		UTexture2D* RoughnessTex,
		const float TileWorldSizeCm,
		const FLinearColor& TintColor,
		const bool bAlsoSplineMesh,
		FString& OutError)
	{
		if (!Mat)
		{
			OutError = TEXT("PopulatePBRSidewalkOrPlazaMaterial: Mat 为空");
			return false;
		}
		if (!AlbedoTex || !NormalTex)
		{
			OutError = TEXT("缺少 Megascans 人行道/混凝土 PBR 贴图");
			return false;
		}

		ResetExistingMaterialGraph(Mat);
		Mat->bUsedWithInstancedStaticMeshes = true;
		Mat->bUsedWithSplineMeshes = bAlsoSplineMesh;
		Mat->bUsedWithStaticLighting = true;

		auto* WorldPos = AddMatExpr<UMaterialExpressionWorldPosition>(Mat, -1080, -140);
		auto* WorldPosXY = AddMatExpr<UMaterialExpressionComponentMask>(Mat, -900, -140);
		WorldPosXY->R = true;
		WorldPosXY->G = true;
		WorldPosXY->B = false;
		WorldPosXY->A = false;
		WorldPosXY->Input.Connect(0, WorldPos);

		auto* InvTileParam = AddMatExpr<UMaterialExpressionScalarParameter>(Mat, -900, -20);
		InvTileParam->ParameterName = TEXT("TileScale");
		InvTileParam->Group = TEXT("Surface");
		InvTileParam->DefaultValue = 1.0f / FMath::Max(25.0f, TileWorldSizeCm);

		auto* UVMul = AddMatExpr<UMaterialExpressionMultiply>(Mat, -720, -100);
		UVMul->A.Connect(0, WorldPosXY);
		UVMul->B.Connect(0, InvTileParam);

		auto* AlbedoSample = AddMatExpr<UMaterialExpressionTextureSampleParameter2D>(Mat, -480, -260);
		AlbedoSample->ParameterName = TEXT("SurfaceAlbedo");
		AlbedoSample->Group = TEXT("Textures");
		AlbedoSample->Texture = AlbedoTex;
		AlbedoSample->SamplerType = UMaterialExpressionTextureBase::GetSamplerTypeForTexture(AlbedoTex);
		AlbedoSample->Coordinates.Connect(0, UVMul);

		auto* NormalSample = AddMatExpr<UMaterialExpressionTextureSampleParameter2D>(Mat, -480, -60);
		NormalSample->ParameterName = TEXT("SurfaceNormal");
		NormalSample->Group = TEXT("Textures");
		NormalSample->Texture = NormalTex;
		NormalSample->SamplerType = UMaterialExpressionTextureBase::GetSamplerTypeForTexture(NormalTex);
		NormalSample->Coordinates.Connect(0, UVMul);

		auto* TintConst = AddMatExpr<UMaterialExpressionConstant3Vector>(Mat, -480, -400);
		TintConst->Constant = TintColor;

		auto* BaseMul = AddMatExpr<UMaterialExpressionMultiply>(Mat, -200, -280);
		BaseMul->A.Connect(0, AlbedoSample);
		BaseMul->B.Connect(0, TintConst);

		UMaterialEditorOnlyData* EditorData = Mat->GetEditorOnlyData();
		EditorData->BaseColor.Connect(0, BaseMul);
		EditorData->Normal.Connect(0, NormalSample);

		if (RoughnessTex)
		{
			auto* RoughSample = AddMatExpr<UMaterialExpressionTextureSampleParameter2D>(Mat, -480, 140);
			RoughSample->ParameterName = TEXT("SurfaceRoughness");
			RoughSample->Group = TEXT("Textures");
			RoughSample->Texture = RoughnessTex;
			RoughSample->SamplerType = UMaterialExpressionTextureBase::GetSamplerTypeForTexture(RoughnessTex);
			RoughSample->Coordinates.Connect(0, UVMul);
			EditorData->Roughness.Connect(1, RoughSample);
		}
		else
		{
			auto* RoughConst = AddMatExpr<UMaterialExpressionConstant>(Mat, -200, 140);
			RoughConst->R = 0.86f;
			EditorData->Roughness.Connect(0, RoughConst);
		}

		if (AOTex)
		{
			auto* AOSample = AddMatExpr<UMaterialExpressionTextureSampleParameter2D>(Mat, -480, 340);
			AOSample->ParameterName = TEXT("SurfaceAO");
			AOSample->Group = TEXT("Textures");
			AOSample->Texture = AOTex;
			AOSample->SamplerType = UMaterialExpressionTextureBase::GetSamplerTypeForTexture(AOTex);
			AOSample->Coordinates.Connect(0, UVMul);
			EditorData->AmbientOcclusion.Connect(1, AOSample);
		}

		return CompileAndSaveMaterial(Mat, OutError);
	}

	bool UpgradePBRSidewalkOrPlazaMaterial(
		const TCHAR* AssetObjectPath,
		UTexture2D* AlbedoTex,
		UTexture2D* NormalTex,
		UTexture2D* AOTex,
		UTexture2D* RoughnessTex,
		const float TileWorldSizeCm,
		const FLinearColor& TintColor,
		const bool bAlsoSplineMesh,
		FString& OutError)
	{
		UMaterial* Mat = LoadObject<UMaterial>(nullptr, AssetObjectPath);
		if (!Mat)
		{
			OutError = FString::Printf(TEXT("未找到人行道/地基材质: %s"), AssetObjectPath);
			return false;
		}
		return PopulatePBRSidewalkOrPlazaMaterial(
			Mat, AlbedoTex, NormalTex, AOTex, RoughnessTex,
			TileWorldSizeCm, TintColor, bAlsoSplineMesh, OutError);
	}

	bool UpgradeRealisticTurfMaterial(const TCHAR* AssetObjectPath, FString& OutError)
	{
		UMaterial* Mat = LoadObject<UMaterial>(nullptr, AssetObjectPath);
		if (!Mat)
		{
			OutError = FString::Printf(TEXT("未找到草坪材质: %s"), AssetObjectPath);
			return false;
		}
		ResetExistingMaterialGraph(Mat);
		Mat->bUsedWithInstancedStaticMeshes = true;
		Mat->bUsedWithStaticLighting = true;

		auto* WorldPos = AddMatExpr<UMaterialExpressionWorldPosition>(Mat, -760, -80);
		auto* WorldPosXY = AddMatExpr<UMaterialExpressionComponentMask>(Mat, -580, -80);
		WorldPosXY->R = true;
		WorldPosXY->G = true;
		WorldPosXY->B = false;
		WorldPosXY->A = false;
		WorldPosXY->Input.Connect(0, WorldPos);

		auto* Custom = AddMatExpr<UMaterialExpressionCustom>(Mat, -260, -80);
		Custom->Description = TEXT("RealisticParkTurf");
		Custom->OutputType = CMOT_Float3;
		FCustomOutput& RoughOut = Custom->AdditionalOutputs.AddDefaulted_GetRef();
		RoughOut.OutputName = TEXT("OutRoughness");
		RoughOut.OutputType = CMOT_Float1;
		RebuildCustomOutputsLocal(Custom);

		FCustomInput& InXY = Custom->Inputs.AddDefaulted_GetRef();
		InXY.InputName = TEXT("WorldXY");
		InXY.Input.Connect(0, WorldPosXY);

		Custom->Code = TEXT(
			"float2 p1 = WorldXY * 0.012;\n"
			"float2 p2 = WorldXY * 0.16;\n"
			"float n1 = sin(p1.x) * cos(p1.y) * 0.5 + 0.5;\n"
			"float2 ip = floor(p2); float2 fp = frac(p2); float2 up = fp * fp * (3.0 - 2.0 * fp);\n"
			"float n2 = lerp(lerp(frac(sin(dot(ip + float2(0,0), float2(127.1, 311.7))) * 43758.5453), frac(sin(dot(ip + float2(1,0), float2(127.1, 311.7))) * 43758.5453), up.x),\n"
			"                lerp(frac(sin(dot(ip + float2(0,1), float2(127.1, 311.7))) * 43758.5453), frac(sin(dot(ip + float2(1,1), float2(127.1, 311.7))) * 43758.5453), up.x), up.y);\n"
			"float3 grassDark = float3(0.065, 0.105, 0.042);\n"
			"float3 grassWarm = float3(0.115, 0.155, 0.062);\n"
			"float3 col = lerp(grassDark, grassWarm, saturate(n1 * 0.45 + n2 * 0.55));\n"
			"OutRoughness = lerp(0.92, 0.80, n2);\n"
			"return col;"
		);

		UMaterialEditorOnlyData* EditorData = Mat->GetEditorOnlyData();
		EditorData->BaseColor.Connect(0, Custom);
		EditorData->Roughness.Connect(1, Custom);
		return CompileAndSaveMaterial(Mat, OutError);
	}

	bool IntegrateCitySampleBuildingsAssets(const bool bInspectOnly, FString& OutError)
	{
		FAssetRegistryModule& ARM = FModuleManager::LoadModuleChecked<FAssetRegistryModule>(TEXT("AssetRegistry"));

		TSet<UMaterial*> CollectedBaseMaterials;
		TSet<UTexture2D*> CollectedTextures;

		auto CollectMaterialAndTextures = [&](UMaterialInterface* MatIface)
		{
			if (!MatIface) return;
			if (UMaterial* BaseMat = MatIface->GetMaterial())
			{
				CollectedBaseMaterials.Add(BaseMat);
			}
			TArray<UTexture*> UsedTextures;
			MatIface->GetUsedTextures(UsedTextures, EMaterialQualityLevel::Num, true, GMaxRHIFeatureLevel, true);
			for (UTexture* Tex : UsedTextures)
			{
				if (UTexture2D* Tex2D = Cast<UTexture2D>(Tex))
				{
					CollectedTextures.Add(Tex2D);
				}
			}
		};

		const TCHAR* ScanDirs[] = {
			TEXT("/Game/Building/SF/C"),
			TEXT("/Game/Building/SF/D"),
			TEXT("/Game/Building/NY/A"),
			TEXT("/Game/Prop/CITY/Kit_BusStop"),
			TEXT("/Game/Prop/Kit_roof_AC_Unit_B"),
			TEXT("/Game/Prop/Kit_roof_door_stair_RR"),
			TEXT("/Game/Prop/Kit_roof_border_RR"),
			TEXT("/Game/Prop/Kit_roof_exhaust_RR"),
			TEXT("/Game/Megascans/Surfaces/Dirty_Sidewalk_2x2_M_00"),
			TEXT("/Game/Megascans/Surfaces/Rough_Concrete_Floor_2x2")
		};

		int32 MeshCount = 0;
		for (const TCHAR* DirPath : ScanDirs)
		{
			TArray<FAssetData> Assets;
			ARM.Get().GetAssetsByPath(FName(DirPath), Assets, true);
			for (const FAssetData& AD : Assets)
			{
				const FName ClsName = AD.AssetClassPath.GetAssetName();
				if (ClsName == FName(TEXT("StaticMesh")))
				{
					if (UStaticMesh* SM = Cast<UStaticMesh>(AD.GetAsset()))
					{
						++MeshCount;
						const FBox Box = SM->GetBoundingBox();
						const FVector Size = Box.GetSize();
						const FVector AvgN = MeasureHorizontalFacadeNormal(SM);
						TArray<FString> SlotInfo;
						for (const FStaticMaterial& Slot : SM->GetStaticMaterials())
						{
							CollectMaterialAndTextures(Slot.MaterialInterface);
							const UMaterial* BM = Slot.MaterialInterface ? Slot.MaterialInterface->GetMaterial() : nullptr;
							SlotInfo.Add(FString::Printf(TEXT("%s[BM=%d]"),
								Slot.MaterialInterface ? *Slot.MaterialInterface->GetName() : TEXT("NULL"),
								BM ? static_cast<int32>(BM->BlendMode) : -1));
						}
						UE_LOG(LogRoadProceduralGen, Log,
							TEXT("[BLDG MESH] %-38s | Size=(%6.1f,%6.1f,%6.1f) Min=(%6.1f,%6.1f,%6.1f) Max=(%6.1f,%6.1f,%6.1f) | HorizN=(%5.2f,%5.2f) | Nanite=%d | Mats=%d [%s]"),
							*SM->GetName(),
							Size.X, Size.Y, Size.Z,
							Box.Min.X, Box.Min.Y, Box.Min.Z,
							Box.Max.X, Box.Max.Y, Box.Max.Z,
							AvgN.X, AvgN.Y,
							SM->NaniteSettings.bEnabled ? 1 : 0,
							SlotInfo.Num(),
							*FString::Join(SlotInfo, TEXT(", ")));
					}
				}
				else if (ClsName == FName(TEXT("Material")) || ClsName == FName(TEXT("MaterialInstanceConstant")))
				{
					CollectMaterialAndTextures(Cast<UMaterialInterface>(AD.GetAsset()));
				}
				else if (ClsName == FName(TEXT("Texture2D")))
				{
					if (UTexture2D* Tex2D = Cast<UTexture2D>(AD.GetAsset()))
					{
						CollectedTextures.Add(Tex2D);
					}
				}
			}
		}

		// 同步扫描 Building 共享母材质与贴图目录，确保依赖链上的所有 BaseMaterial 与 >2K 贴图都被收敛
		for (const TCHAR* SharedDir : { TEXT("/Game/Building/Material"), TEXT("/Game/Building/Texture"), TEXT("/Game/Prop/Material"), TEXT("/Game/Textures") })
		{
			TArray<FAssetData> Assets;
			ARM.Get().GetAssetsByPath(FName(SharedDir), Assets, true);
			for (const FAssetData& AD : Assets)
			{
				const FName ClsName = AD.AssetClassPath.GetAssetName();
				if (ClsName == FName(TEXT("Material")))
				{
					if (UMaterial* BaseMat = Cast<UMaterial>(AD.GetAsset()))
					{
						CollectedBaseMaterials.Add(BaseMat);
					}
				}
				else if (ClsName == FName(TEXT("Texture2D")))
				{
					if (UTexture2D* Tex2D = Cast<UTexture2D>(AD.GetAsset()))
					{
						CollectedTextures.Add(Tex2D);
					}
				}
			}
		}

		// 打印原有对比基准网格尺寸与材质
		for (const TCHAR* BaselinePath : {
			TEXT("/Game/Blender2UE/StreetPropsAndFoliageKit/Meshes/SM_Prop_BusShelter.SM_Prop_BusShelter"),
			TEXT("/Game/Blender2UE/DioramaBoxKit/Meshes/SM_Diorama_PlotPlaza_10x10.SM_Diorama_PlotPlaza_10x10"),
			TEXT("/Game/Blender2UE/DioramaBoxKit/Meshes/SM_Diorama_PlotGrass_10x10.SM_Diorama_PlotGrass_10x10"),
			TEXT("/Game/Blender2UE/RoadKit/Meshes/SM_Road_Sidewalk_1m.SM_Road_Sidewalk_1m")
		})
		{
			if (UStaticMesh* BaseSM = LoadObject<UStaticMesh>(nullptr, BaselinePath))
			{
				const FBox Box = BaseSM->GetBoundingBox();
				const FVector Size = Box.GetSize();
				const FVector AvgN = MeasureHorizontalFacadeNormal(BaseSM);
				UE_LOG(LogRoadProceduralGen, Log,
					TEXT("[BASELINE] %-34s | Size=(%6.1f,%6.1f,%6.1f) Min=(%6.1f,%6.1f,%6.1f) Max=(%6.1f,%6.1f,%6.1f) | HorizN=(%5.2f,%5.2f)"),
					*BaseSM->GetName(),
					Size.X, Size.Y, Size.Z,
					Box.Min.X, Box.Min.Y, Box.Min.Z,
					Box.Max.X, Box.Max.Y, Box.Max.Z,
					AvgN.X, AvgN.Y);
			}
		}

		UE_LOG(LogRoadProceduralGen, Log,
			TEXT("=== CitySample 建筑资产实测汇总：Meshes=%d | BaseMaterials=%d | Textures=%d ==="),
			MeshCount, CollectedBaseMaterials.Num(), CollectedTextures.Num());

		if (bInspectOnly)
		{
			return true;
		}

		// 1. 补齐所有底层材质的 ISM 渲染标志
		int32 UpdatedMatCount = 0;
		for (UMaterial* BaseMat : CollectedBaseMaterials)
		{
			if (!BaseMat || BaseMat->GetOutermost()->GetName().StartsWith(TEXT("/Engine/")))
			{
				continue;
			}
			if (!BaseMat->bUsedWithInstancedStaticMeshes || !BaseMat->bUsedWithStaticLighting)
			{
				BaseMat->Modify();
				BaseMat->bUsedWithInstancedStaticMeshes = true;
				BaseMat->bUsedWithStaticLighting = true;
				FString SaveErr;
				if (CompileAndSaveMaterial(BaseMat, SaveErr))
				{
					++UpdatedMatCount;
				}
				else
				{
					UE_LOG(LogRoadProceduralGen, Warning, TEXT("[BLDG MAT WARN] %s: %s"), *BaseMat->GetName(), *SaveErr);
				}
			}
		}

		// 2. 收敛超 2K 贴图 LODBias <= 2K，并关闭 Dirty_Sidewalk / Rough_Concrete 的 VT 保证 3/4 斜视角清晰度
		int32 ConvergedTexCount = 0;
		for (UTexture2D* Tex : CollectedTextures)
		{
			if (!Tex || Tex->GetOutermost()->GetName().StartsWith(TEXT("/Engine/")))
			{
				continue;
			}
			const int32 MaxDim = FMath::Max(Tex->Source.GetSizeX(), Tex->Source.GetSizeY());
			int32 DesiredBias = 0;
			int32 Dim = MaxDim;
			while (Dim > 2048)
			{
				Dim >>= 1;
				++DesiredBias;
			}
			const FString TexPath = Tex->GetPathName();
			const bool bIsSurfaceTex = TexPath.Contains(TEXT("/Dirty_Sidewalk_2x2_M_00/"))
				|| TexPath.Contains(TEXT("/Rough_Concrete_Floor_2x2/"));
			const bool bNeedDisableVT = bIsSurfaceTex && Tex->VirtualTextureStreaming;
			const bool bNeedBias = (DesiredBias > 0 && Tex->LODBias < DesiredBias);
			if (bNeedBias || bNeedDisableVT)
			{
				Tex->Modify();
				if (bNeedBias)
				{
					Tex->LODBias = DesiredBias;
				}
				if (bNeedDisableVT)
				{
					Tex->VirtualTextureStreaming = false;
				}
				Tex->PostEditChange();
				Tex->MarkPackageDirty();
				FString SaveErr;
				if (SaveGeneratedPackage(Tex, SaveErr))
				{
					++ConvergedTexCount;
				}
			}
		}

		// 3. 升级人行道、退界广场、公园草坪与屋顶混凝土封板 PBR 材质
		UTexture2D* SidewalkAlbedo = LoadObject<UTexture2D>(nullptr, TEXT("/Game/Megascans/Surfaces/Dirty_Sidewalk_2x2_M_00/ugxjcdpn_4K_Albedo_noEdge.ugxjcdpn_4K_Albedo_noEdge"));
		UTexture2D* SidewalkNormal = LoadObject<UTexture2D>(nullptr, TEXT("/Game/Megascans/Surfaces/Dirty_Sidewalk_2x2_M_00/ugxjcdpn_4K_Normal.ugxjcdpn_4K_Normal"));
		UTexture2D* SidewalkAO = LoadObject<UTexture2D>(nullptr, TEXT("/Game/Megascans/Surfaces/Dirty_Sidewalk_2x2_M_00/ugxjcdpn_4K_AO.ugxjcdpn_4K_AO"));
		UTexture2D* SidewalkRough = LoadObject<UTexture2D>(nullptr, TEXT("/Game/Megascans/Surfaces/Dirty_Sidewalk_2x2_M_00/ugxjcdpn_4K_Roughness.ugxjcdpn_4K_Roughness"));
		UTexture2D* RoofConcreteC = LoadObject<UTexture2D>(nullptr, TEXT("/Game/Megascans/Surfaces/Rough_Concrete_Floor_2x2/Rough_Concrete_Floor_2x2_C.Rough_Concrete_Floor_2x2_C"));
		UTexture2D* RoofConcreteN = LoadObject<UTexture2D>(nullptr, TEXT("/Game/Megascans/Surfaces/Rough_Concrete_Floor_2x2/Rough_Concrete_Floor_2x2_N.Rough_Concrete_Floor_2x2_N"));

		if (SidewalkAlbedo && SidewalkNormal)
		{
			FString MatErr;
			UpgradePBRSidewalkOrPlazaMaterial(
				TEXT("/Game/Blender2UE/RoadKit/Meshes/M_Road_Sidewalk_Concrete.M_Road_Sidewalk_Concrete"),
				SidewalkAlbedo, SidewalkNormal, SidewalkAO, SidewalkRough,
				220.0f, FLinearColor(1.08f, 1.07f, 1.05f), true, MatErr);
			UpgradePBRSidewalkOrPlazaMaterial(
				TEXT("/Game/Blender2UE/RoadExtendedKit/Meshes/M_Road_Sidewalk_Concrete.M_Road_Sidewalk_Concrete"),
				SidewalkAlbedo, SidewalkNormal, SidewalkAO, SidewalkRough,
				220.0f, FLinearColor(1.08f, 1.07f, 1.05f), true, MatErr);
			UpgradePBRSidewalkOrPlazaMaterial(
				TEXT("/Game/Blender2UE/DioramaBoxKit/Meshes/M_Diorama_PlazaStone.M_Diorama_PlazaStone"),
				SidewalkAlbedo, SidewalkNormal, SidewalkAO, SidewalkRough,
				260.0f, FLinearColor(0.95f, 0.94f, 0.92f), false, MatErr);
		}
		{
			FString TurfErr;
			UpgradeRealisticTurfMaterial(TEXT("/Game/Blender2UE/DioramaBoxKit/Meshes/M_Diorama_TurfTop.M_Diorama_TurfTop"), TurfErr);
		}

		UMaterial* RoofConcreteMat = nullptr;
		if (RoofConcreteC && RoofConcreteN)
		{
			RoofConcreteMat = CreateOrResetMaterialAsset(RoadProceduralMatPath, TEXT("M_Road_Roof_Concrete"));
			FString RoofErr;
			if (!PopulatePBRSidewalkOrPlazaMaterial(
				RoofConcreteMat,
				RoofConcreteC, RoofConcreteN, nullptr, nullptr,
				240.0f, FLinearColor(0.72f, 0.71f, 0.70f), false, RoofErr))
			{
				UE_LOG(LogRoadProceduralGen, Warning, TEXT("[ROOF MAT WARN] %s"), *RoofErr);
			}
		}

		// 3b. 生成独立屋顶混凝土封板 StaticMesh（克隆 PlotPlaza 几何但绑定 M_Road_Roof_Concrete，避免与地面广场 ISM 冲突）
		auto LoadMeshOpt = [](const TCHAR* Path) -> UStaticMesh*
		{
			return LoadObject<UStaticMesh>(nullptr, Path);
		};

		UStaticMesh* RoofSlabMesh = nullptr;
		if (UStaticMesh* SrcPlazaMesh = LoadMeshOpt(TEXT("/Game/Blender2UE/DioramaBoxKit/Meshes/SM_Diorama_PlotPlaza_10x10.SM_Diorama_PlotPlaza_10x10")))
		{
			const FString RoofSlabPkgPath = FString::Printf(TEXT("%s/SM_Road_RoofSlab_10x10"), RoadProceduralBasePath);
			UPackage* RoofPkg = CreatePackage(*RoofSlabPkgPath);
			RoofPkg->FullyLoad();
			RoofSlabMesh = DuplicateObject<UStaticMesh>(SrcPlazaMesh, RoofPkg, TEXT("SM_Road_RoofSlab_10x10"));
			if (RoofSlabMesh)
			{
				RoofSlabMesh->SetFlags(RF_Public | RF_Standalone);
				if (RoofConcreteMat)
				{
					TArray<FStaticMaterial>& RoofMats = RoofSlabMesh->GetStaticMaterials();
					if (RoofMats.Num() > 0)
					{
						RoofMats[0].MaterialInterface = RoofConcreteMat;
					}
					else
					{
						RoofMats.Add(FStaticMaterial(RoofConcreteMat));
					}
				}
				RoofSlabMesh->PostEditChange();
				RoofSlabMesh->MarkPackageDirty();
				FAssetRegistryModule::AssetCreated(RoofSlabMesh);
				FString SlabErr;
				if (!SaveGeneratedPackage(RoofSlabMesh, SlabErr))
				{
					UE_LOG(LogRoadProceduralGen, Warning, TEXT("[ROOF SLAB WARN] %s"), *SlabErr);
				}
			}
		}

		// 4. 按实测精确尺寸绑定 3 套写实建筑套件、写实公交站亭与屋顶设备至 DA_RoadProceduralStyle_CN
		const FString DAPath = FString::Printf(TEXT("%s/DA_RoadProceduralStyle_CN.DA_RoadProceduralStyle_CN"), RoadProceduralBasePath);
		URoadProceduralStyleDataAsset* StyleDA = LoadObject<URoadProceduralStyleDataAsset>(nullptr, *DAPath);
		if (!StyleDA)
		{
			OutError = FString::Printf(TEXT("无法加载 DA_RoadProceduralStyle_CN: %s"), *DAPath);
			return false;
		}

		// Suite 1: SF_C (旧金山暖米色石灰岩立面 — 实测 Wall 150cm, CornerEx 200x200cm, L1=500 L2=400 L3=400, +X朝外, -Y延展)
		FModularRealisticBuildingKit KitSFC;
		KitSFC.KitName = TEXT("CitySample_SF_C");
		KitSFC.BayWidthCm = 150.0f;
		KitSFC.CornerArmXCm = 200.0f;
		KitSFC.CornerArmYCm = 200.0f;
		KitSFC.L1HeightCm = 500.0f;
		KitSFC.L2HeightCm = 400.0f;
		KitSFC.L3HeightCm = 400.0f;
		KitSFC.KitScale = 0.72f;
		KitSFC.bL3IsParapetCrown = false;
		KitSFC.MinBaysW = 5;
		KitSFC.MaxBaysW = 7;
		KitSFC.MinBaysD = 3;
		KitSFC.MaxBaysD = 4;
		KitSFC.MinFloors = 2;
		KitSFC.MaxFloors = 3;
		if (UStaticMesh* M = LoadMeshOpt(TEXT("/Game/Building/SF/C/Kit_Bldg_SFC_L1_A/Mesh/SM_BLDG_SFC_L1_A1_Wall_01_N1.SM_BLDG_SFC_L1_A1_Wall_01_N1"))) KitSFC.L1_Walls.Add(M);
		if (UStaticMesh* M = LoadMeshOpt(TEXT("/Game/Building/SF/C/Kit_Bldg_SFC_L1_A/Mesh/SM_BLDG_SFC_L1_A1_Wall_02_N1.SM_BLDG_SFC_L1_A1_Wall_02_N1")))
		{
			KitSFC.L1_Walls.Add(M);
			KitSFC.L1_Entrances.Add(M);
		}
		KitSFC.L1_CornerEx = LoadMeshOpt(TEXT("/Game/Building/SF/C/Kit_Bldg_SFC_L1_A/Mesh/SM_BLDG_SFC_L1_A1_CornerEx_01_N1.SM_BLDG_SFC_L1_A1_CornerEx_01_N1"));
		if (UStaticMesh* M = LoadMeshOpt(TEXT("/Game/Building/SF/C/Kit_Bldg_SFC_L2_A/Mesh/SM_BLDG_SFC_L2_A1_Wall_01_N1.SM_BLDG_SFC_L2_A1_Wall_01_N1"))) KitSFC.L2_Walls.Add(M);
		KitSFC.L2_CornerEx = LoadMeshOpt(TEXT("/Game/Building/SF/C/Kit_Bldg_SFC_L2_A/Mesh/SM_BLDG_SFC_L2_A1_CornerEx_01_N1.SM_BLDG_SFC_L2_A1_CornerEx_01_N1"));
		if (UStaticMesh* M = LoadMeshOpt(TEXT("/Game/Building/SF/C/Kit_Bldg_SFC_L3_A/Mesh/SM_BLDG_SFC_L3_A1_Wall_01_N1.SM_BLDG_SFC_L3_A1_Wall_01_N1"))) KitSFC.L3_Walls.Add(M);
		KitSFC.L3_CornerEx = LoadMeshOpt(TEXT("/Game/Building/SF/C/Kit_Bldg_SFC_L3_A/Mesh/SM_BLDG_SFC_L3_A1_CornerEx_01_N1.SM_BLDG_SFC_L3_A1_CornerEx_01_N1"));

		// Suite 2: SF_D (旧金山明快白石材+棕金属框 — 实测 Wall 545cm, CornerEx ArmX=545 ArmY=450, L1=550 L2=500 L3女儿墙=172; 剔除含WorldGrid的L01_Wall_02)
		FModularRealisticBuildingKit KitSFD;
		KitSFD.KitName = TEXT("CitySample_SF_D");
		KitSFD.BayWidthCm = 545.0f;
		KitSFD.CornerArmXCm = 545.0f;
		KitSFD.CornerArmYCm = 450.0f;
		KitSFD.L1HeightCm = 550.0f;
		KitSFD.L2HeightCm = 500.0f;
		KitSFD.L3HeightCm = 172.0f;
		KitSFD.KitScale = 0.62f;
		KitSFD.bL3IsParapetCrown = true;
		KitSFD.MinBaysW = 1;
		KitSFD.MaxBaysW = 1;
		KitSFD.MinBaysD = 0;
		KitSFD.MaxBaysD = 0;
		KitSFD.MinFloors = 2;
		KitSFD.MaxFloors = 2;
		if (UStaticMesh* M = LoadMeshOpt(TEXT("/Game/Building/SF/D/Kit_Bldg_SFD_L1_A/Mesh/SM_BLDG_SFD_L01_A_Wall_01_N1.SM_BLDG_SFD_L01_A_Wall_01_N1"))) KitSFD.L1_Walls.Add(M);
		if (UStaticMesh* M = LoadMeshOpt(TEXT("/Game/Building/SF/D/Kit_Bldg_SFD_L1_A/Mesh/SM_BLDG_SFD_L01_A_Entrance_01_N1.SM_BLDG_SFD_L01_A_Entrance_01_N1"))) KitSFD.L1_Entrances.Add(M);
		KitSFD.L1_CornerEx = LoadMeshOpt(TEXT("/Game/Building/SF/D/Kit_Bldg_SFD_L1_A/Mesh/SM_BLDG_SFD_L01_A_CornerEx_N1.SM_BLDG_SFD_L01_A_CornerEx_N1"));
		if (UStaticMesh* M = LoadMeshOpt(TEXT("/Game/Building/SF/D/Kit_Bldg_SFD_L2_A/Mesh/SM_BLDG_SFD_L02_A_Wall_01_N1.SM_BLDG_SFD_L02_A_Wall_01_N1"))) KitSFD.L2_Walls.Add(M);
		if (UStaticMesh* M = LoadMeshOpt(TEXT("/Game/Building/SF/D/Kit_Bldg_SFD_L2_A/Mesh/SM_BLDG_SFD_L02_A_Wall_02_N1.SM_BLDG_SFD_L02_A_Wall_02_N1"))) KitSFD.L2_Walls.Add(M);
		KitSFD.L2_CornerEx = LoadMeshOpt(TEXT("/Game/Building/SF/D/Kit_Bldg_SFD_L2_A/Mesh/SM_BLDG_SFD_L02_A_CornerEx_N1.SM_BLDG_SFD_L02_A_CornerEx_N1"));
		if (UStaticMesh* M = LoadMeshOpt(TEXT("/Game/Building/SF/D/Kit_Bldg_SFD_L3_A/Mesh/SM_BLDG_SFD_L03_A_Wall_09_N1.SM_BLDG_SFD_L03_A_Wall_09_N1"))) KitSFD.L3_Walls.Add(M);
		KitSFD.L3_CornerEx = LoadMeshOpt(TEXT("/Game/Building/SF/D/Kit_Bldg_SFD_L3_A/Mesh/SM_BLDG_SFD_L03_A_CornerEx_N1.SM_BLDG_SFD_L03_A_CornerEx_N1"));

		// Suite 3: NY_A (纽约砖墙+红金属底商 — 实测 Wall 175cm, CornerEx 50x50cm, L1=475 L2=325 L3=325带檐口; 仅用等宽175cm且MinZ=0构件)
		FModularRealisticBuildingKit KitNYA;
		KitNYA.KitName = TEXT("CitySample_NY_A");
		KitNYA.BayWidthCm = 175.0f;
		KitNYA.CornerArmXCm = 50.0f;
		KitNYA.CornerArmYCm = 50.0f;
		KitNYA.L1HeightCm = 475.0f;
		KitNYA.L2HeightCm = 325.0f;
		KitNYA.L3HeightCm = 325.0f;
		KitNYA.KitScale = 0.80f;
		KitNYA.bL3IsParapetCrown = false;
		KitNYA.MinBaysW = 5;
		KitNYA.MaxBaysW = 7;
		KitNYA.MinBaysD = 4;
		KitNYA.MaxBaysD = 5;
		KitNYA.MinFloors = 2;
		KitNYA.MaxFloors = 3;
		if (UStaticMesh* M = LoadMeshOpt(TEXT("/Game/Building/NY/A/Kit_Bldg_NYA_L1_A/Mesh/SM_BLDG_NYA_L1_A_Wall_02_N1.SM_BLDG_NYA_L1_A_Wall_02_N1")))
		{
			KitNYA.L1_Walls.Add(M);
			KitNYA.L1_Entrances.Add(M);
		}
		KitNYA.L1_CornerEx = LoadMeshOpt(TEXT("/Game/Building/NY/A/Kit_Bldg_NYA_L1_A/Mesh/SM_BLDG_NYA_L1_A_CornerEx_01_N1.SM_BLDG_NYA_L1_A_CornerEx_01_N1"));
		if (UStaticMesh* M = LoadMeshOpt(TEXT("/Game/Building/NY/A/Kit_Bldg_NYA_L2_A/Mesh/SM_BLDG_NYA_L2_A_Wall_01_N1.SM_BLDG_NYA_L2_A_Wall_01_N1"))) KitNYA.L2_Walls.Add(M);
		if (UStaticMesh* M = LoadMeshOpt(TEXT("/Game/Building/NY/A/Kit_Bldg_NYA_L2_A/Mesh/SM_BLDG_NYA_L2_A_Wall_02_N1.SM_BLDG_NYA_L2_A_Wall_02_N1"))) KitNYA.L2_Walls.Add(M);
		KitNYA.L2_CornerEx = LoadMeshOpt(TEXT("/Game/Building/NY/A/Kit_Bldg_NYA_L2_A/Mesh/SM_BLDG_NYA_L2_A_CornerEx_01_N1.SM_BLDG_NYA_L2_A_CornerEx_01_N1"));
		if (UStaticMesh* M = LoadMeshOpt(TEXT("/Game/Building/NY/A/Kit_Bldg_NYA_L3_A/Mesh/SM_BLDG_NYA_L3_A_Wall_01_N1.SM_BLDG_NYA_L3_A_Wall_01_N1"))) KitNYA.L3_Walls.Add(M);
		if (UStaticMesh* M = LoadMeshOpt(TEXT("/Game/Building/NY/A/Kit_Bldg_NYA_L3_A/Mesh/SM_BLDG_NYA_L3_A_Wall_02_N1.SM_BLDG_NYA_L3_A_Wall_02_N1"))) KitNYA.L3_Walls.Add(M);
		KitNYA.L3_CornerEx = LoadMeshOpt(TEXT("/Game/Building/NY/A/Kit_Bldg_NYA_L3_A/Mesh/SM_BLDG_NYA_L3_A_CornerEx_01_N1.SM_BLDG_NYA_L3_A_CornerEx_01_N1"));

		StyleDA->Modify();
		StyleDA->RoadsideDistrict.bPreferRealisticCitySampleBuildings = true;
		StyleDA->RoadsideDistrict.RealisticResidentialKits.Reset();
		if (KitSFC.IsValidKit()) StyleDA->RoadsideDistrict.RealisticResidentialKits.Add(KitSFC);
		if (KitSFD.IsValidKit()) StyleDA->RoadsideDistrict.RealisticResidentialKits.Add(KitSFD);

		StyleDA->RoadsideDistrict.RealisticCommercialKits.Reset();
		if (KitNYA.IsValidKit()) StyleDA->RoadsideDistrict.RealisticCommercialKits.Add(KitNYA);
		if (KitSFC.IsValidKit()) StyleDA->RoadsideDistrict.RealisticCommercialKits.Add(KitSFC);

		StyleDA->RoadsideDistrict.RealisticIndustrialKits.Reset();
		if (KitNYA.IsValidKit())
		{
			FModularRealisticBuildingKit KitInd = KitNYA;
			KitInd.KitName = TEXT("CitySample_NY_A_Industrial");
			KitInd.MinFloors = 1;
			KitInd.MaxFloors = 2;
			StyleDA->RoadsideDistrict.RealisticIndustrialKits.Add(KitInd);
		}

		if (UStaticMesh* CSBusStop = LoadMeshOpt(TEXT("/Game/Prop/CITY/Kit_BusStop/Mesh/SM_CTY_BusStop_A01_N1.SM_CTY_BusStop_A01_N1")))
		{
			StyleDA->RoadsideDistrict.Prop_BusShelter = CSBusStop;
		}
		StyleDA->RoadsideDistrict.Roof_FlatCapSlab = RoofSlabMesh;
		StyleDA->RoadsideDistrict.RoofConcreteMaterial = RoofConcreteMat;
		StyleDA->RoadsideDistrict.Roof_ACUnit = LoadMeshOpt(TEXT("/Game/Prop/Kit_roof_AC_Unit_B/Mesh/SM_roof_AC_Unit_B_01_N1.SM_roof_AC_Unit_B_01_N1"));
		StyleDA->RoadsideDistrict.Roof_DoorStair = LoadMeshOpt(TEXT("/Game/Prop/Kit_roof_door_stair_RR/Mesh/SM_roof_door_stair_N1.SM_roof_door_stair_N1"));
		StyleDA->RoadsideDistrict.Roof_Exhaust = LoadMeshOpt(TEXT("/Game/Prop/Kit_roof_exhaust_RR/Mesh/SM_roof_exhaust_a_N1.SM_roof_exhaust_a_N1"));
		StyleDA->RoadsideDistrict.Roof_Border = LoadMeshOpt(TEXT("/Game/Prop/Kit_roof_border_RR/Mesh/SM_roof_border_N1.SM_roof_border_N1"));

		StyleDA->PostEditChange();
		StyleDA->MarkPackageDirty();
		if (!SaveGeneratedPackage(StyleDA, OutError))
		{
			return false;
		}

		UE_LOG(LogRoadProceduralGen, Log,
			TEXT("=== IntegrateCitySampleBuildings 完成：ResKits=%d ComKits=%d IndKits=%d | BusStop=%s | ISM材质更新=%d | >2K贴图收敛=%d ==="),
			StyleDA->RoadsideDistrict.RealisticResidentialKits.Num(),
			StyleDA->RoadsideDistrict.RealisticCommercialKits.Num(),
			StyleDA->RoadsideDistrict.RealisticIndustrialKits.Num(),
			StyleDA->RoadsideDistrict.Prop_BusShelter ? *StyleDA->RoadsideDistrict.Prop_BusShelter->GetName() : TEXT("NULL"),
			UpdatedMatCount,
			ConvergedTexCount);
		return true;
	}
}

int32 URoadProceduralAssetsBuilderCommandlet::Main(const FString& Params)
{
	UE_LOG(LogRoadProceduralGen, Log, TEXT("=== Phase 0: 开始生成程序化道路材质与默认样式 DataAsset ==="));

	FString BuildErr;
	if (Params.Contains(TEXT("IntegrateCitySampleBuildings")) || FParse::Param(FCommandLine::Get(), TEXT("IntegrateCitySampleBuildings")))
	{
		const bool bInspectOnly = Params.Contains(TEXT("InspectOnly")) || FParse::Param(FCommandLine::Get(), TEXT("InspectOnly"));
		if (!IntegrateCitySampleBuildingsAssets(bInspectOnly, BuildErr))
		{
			UE_LOG(LogRoadProceduralGen, Error, TEXT("CitySample 写实建筑与街区资产接入失败: %s"), *BuildErr);
			return 1;
		}
		return 0;
	}
	if (Params.Contains(TEXT("UpgradeRoadAsphaltAndStreetLamp")) || FParse::Param(FCommandLine::Get(), TEXT("UpgradeRoadAsphaltAndStreetLamp")))
	{
		if (!UpgradeRoadAsphaltAndStreetLamp(BuildErr))
		{
			UE_LOG(LogRoadProceduralGen, Error, TEXT("沥青材质与路灯模型升级失败: %s"), *BuildErr);
			return 1;
		}
		return 0;
	}
	if (Params.Contains(TEXT("IntegrateCitySampleTierA")) || FParse::Param(FCommandLine::Get(), TEXT("IntegrateCitySampleTierA")))
	{
		const bool bInspectOnly = Params.Contains(TEXT("InspectOnly")) || FParse::Param(FCommandLine::Get(), TEXT("InspectOnly"));
		if (!IntegrateCitySampleTierAAssets(bInspectOnly, BuildErr))
		{
			UE_LOG(LogRoadProceduralGen, Error, TEXT("CitySample A 级资产接入失败: %s"), *BuildErr);
			return 1;
		}
		return 0;
	}
	if (Params.Contains(TEXT("OnlySignalLensMaterials")) || FParse::Param(FCommandLine::Get(), TEXT("OnlySignalLensMaterials")))
	{
		if (!UpgradeAllTrafficSignalLensMaterials(BuildErr))
		{
			UE_LOG(LogRoadProceduralGen, Error, TEXT("信号灯灯盘材质升级失败: %s"), *BuildErr);
			return 1;
		}
		UE_LOG(LogRoadProceduralGen, Log, TEXT("=== OnlySignalLensMaterials 完成：5 个信号灯灯盘材质已保存 ==="));
		return 0;
	}
	if (FParse::Param(*Params, TEXT("OnlySignalGrid")))
	{
		TArray<FString> MatErrors;
		UStaticMesh* SMAsphalt = LoadRequiredAsset<UStaticMesh>(TEXT("/Game/Blender2UE/RoadKit/Meshes/SM_Road_AsphaltStrip_1m.SM_Road_AsphaltStrip_1m"), MatErrors);
		UTexture2D* TexMicroDetail = LoadRequiredAsset<UTexture2D>(TEXT("/Game/Blender2UE/TexturePacks/CoreAtlases/T_Asphalt_MicroDetail.T_Asphalt_MicroDetail"), MatErrors);
		if (!MatErrors.IsEmpty() || !SMAsphalt || !TexMicroDetail)
		{
			for (const FString& Err : MatErrors)
			{
				UE_LOG(LogRoadProceduralGen, Error, TEXT("%s"), *Err);
			}
			return 1;
		}
		const bool bInvertV = FRoadMarkingCPDDriver::DetectAsphaltStripInvertV(SMAsphalt);
		if (!BuildAsphaltSDFMasterMaterial(TexMicroDetail, bInvertV, BuildErr))
		{
			UE_LOG(LogRoadProceduralGen, Error, TEXT("M_Road_Asphalt_Param 更新失败: %s"), *BuildErr);
			return 1;
		}
		if (!BuildSignalEdgeGridOverlayMaterial(BuildErr))
		{
			UE_LOG(LogRoadProceduralGen, Error, TEXT("M_Road_SignalEdgeGrid 生成失败: %s"), *BuildErr);
			return 1;
		}
		UE_LOG(LogRoadProceduralGen, Log, TEXT("=== OnlySignalGrid 完成：M_Road_Asphalt_Param 与 M_Road_SignalEdgeGrid 已保存 ==="));
		return 0;
	}

	TArray<FString> Errors;

	// 1. 加载核心图集与 RoadKit 基准切片，实测 UV0.y 朝向
	UStaticMesh* SMAsphalt = LoadRequiredAsset<UStaticMesh>(TEXT("/Game/Blender2UE/RoadKit/Meshes/SM_Road_AsphaltStrip_1m.SM_Road_AsphaltStrip_1m"), Errors);
	UTexture2D* TexMicroDetail = LoadRequiredAsset<UTexture2D>(TEXT("/Game/Blender2UE/TexturePacks/CoreAtlases/T_Asphalt_MicroDetail.T_Asphalt_MicroDetail"), Errors);
	UTexture2D* TexTurnArrow = LoadRequiredAsset<UTexture2D>(TEXT("/Game/Blender2UE/TexturePacks/CoreAtlases/T_Road_TurnArrow_Atlas.T_Road_TurnArrow_Atlas"), Errors);
	UTexture2D* TexLaneNumber = LoadRequiredAsset<UTexture2D>(TEXT("/Game/Blender2UE/TexturePacks/CoreAtlases/T_Road_LaneNumber_Atlas.T_Road_LaneNumber_Atlas"), Errors);
	UTexture2D* TexSpecialMarks = LoadRequiredAsset<UTexture2D>(TEXT("/Game/Blender2UE/TexturePacks/CoreAtlases/T_Road_SpecialMarks_Atlas.T_Road_SpecialMarks_Atlas"), Errors);
	UTexture2D* TexSignalFaces = LoadRequiredAsset<UTexture2D>(TEXT("/Game/Blender2UE/TexturePacks/CoreAtlases/T_TL_SignalFaces_Atlas.T_TL_SignalFaces_Atlas"), Errors);
	UTexture2D* TexOverheadSigns = LoadRequiredAsset<UTexture2D>(TEXT("/Game/Blender2UE/TexturePacks/CNRoadSignsPack/T_CN_OverheadLaneSigns_Atlas.T_CN_OverheadLaneSigns_Atlas"), Errors);
	UTexture2D* TexVariableLED = LoadRequiredAsset<UTexture2D>(TEXT("/Game/Blender2UE/TexturePacks/CNRoadSignsPack/T_CN_VariableLaneLED_Atlas.T_CN_VariableLaneLED_Atlas"), Errors);
	UTexture2D* TexTrafficSigns = LoadRequiredAsset<UTexture2D>(TEXT("/Game/Blender2UE/TexturePacks/CoreAtlases/T_TrafficSigns_CN_Atlas.T_TrafficSigns_CN_Atlas"), Errors);

	if (Errors.Num() > 0)
	{
		for (const FString& Err : Errors)
		{
			UE_LOG(LogRoadProceduralGen, Error, TEXT("%s"), *Err);
		}
		return 1;
	}

	const TCHAR* MeterScaleMeshDirs[] = {
		TEXT("/Game/Blender2UE/RoadKit/Meshes"),
		TEXT("/Game/Blender2UE/RoadExtendedKit/Meshes"),
		TEXT("/Game/Blender2UE/CNRoadGantryAndFenceKit/Meshes")
	};
	RepairMeterScaleStaticMeshesInDirs(MeterScaleMeshDirs, Errors);

	const bool bInvertV = FRoadMarkingCPDDriver::DetectAsphaltStripInvertV(SMAsphalt);

	// 2. 构建三大写实母材质（含沥青/水泥双模式）+ 混凝土路缘/人行道 + 信号灯真红黄绿灯盘 + 信号边绿色全息网格
	if (!BuildSignalEdgeGridOverlayMaterial(BuildErr))
	{
		UE_LOG(LogRoadProceduralGen, Error, TEXT("M_Road_SignalEdgeGrid 生成失败: %s"), *BuildErr);
		return 1;
	}
	UMaterial* MatAsphaltParam = BuildAsphaltSDFMasterMaterial(TexMicroDetail, bInvertV, BuildErr);
	if (!MatAsphaltParam)
	{
		UE_LOG(LogRoadProceduralGen, Error, TEXT("M_Road_Asphalt_Param 生成失败: %s"), *BuildErr);
		return 1;
	}

	UMaterial* MatIntersection = BuildIntersectionAsphaltMaterial(TexMicroDetail, BuildErr);
	if (!MatIntersection)
	{
		UE_LOG(LogRoadProceduralGen, Error, TEXT("M_Road_Intersection_Asphalt 生成失败: %s"), *BuildErr);
		return 1;
	}

	UMaterialInstanceConstant* MICConcreteParam = CreateSurfaceModeMIC(MatAsphaltParam, TEXT("MI_Road_Concrete_Param"), 1.0f, BuildErr);
	UMaterialInstanceConstant* MICIntersectionConcrete = CreateSurfaceModeMIC(MatIntersection, TEXT("MI_Road_Intersection_Concrete"), 1.0f, BuildErr);
	if (!MICConcreteParam || !MICIntersectionConcrete)
	{
		UE_LOG(LogRoadProceduralGen, Error, TEXT("水泥路面材质实例生成失败: %s"), *BuildErr);
		return 1;
	}

	UpgradeConcreteMaterialAsset(
		TEXT("/Game/Blender2UE/RoadKit/Meshes/M_Road_Curb_Concrete.M_Road_Curb_Concrete"),
		TexMicroDetail,
		FLinearColor(0.32f, 0.315f, 0.305f),
		FLinearColor(0.49f, 0.485f, 0.47f),
		100.0f,
		BuildErr);
	UpgradeConcreteMaterialAsset(
		TEXT("/Game/Blender2UE/RoadKit/Meshes/M_Road_Sidewalk_Concrete.M_Road_Sidewalk_Concrete"),
		TexMicroDetail,
		FLinearColor(0.37f, 0.365f, 0.355f),
		FLinearColor(0.55f, 0.54f, 0.525f),
		60.0f,
		BuildErr);
	UpgradeConcreteMaterialAsset(
		TEXT("/Game/Blender2UE/RoadKit/Meshes/M_Road_Guardrail_Concrete.M_Road_Guardrail_Concrete"),
		TexMicroDetail,
		FLinearColor(0.35f, 0.345f, 0.34f),
		FLinearColor(0.50f, 0.495f, 0.485f),
		200.0f,
		BuildErr);
	UpgradeConcreteMaterialAsset(
		TEXT("/Game/Blender2UE/RoadKit/Meshes/M_Road_Bridge_Concrete.M_Road_Bridge_Concrete"),
		TexMicroDetail,
		FLinearColor(0.31f, 0.305f, 0.30f),
		FLinearColor(0.45f, 0.44f, 0.43f),
		0.0f,
		BuildErr);
	UpgradeConcreteMaterialAsset(
		TEXT("/Game/Blender2UE/RoadExtendedKit/Meshes/M_Road_Curb_Concrete.M_Road_Curb_Concrete"),
		TexMicroDetail,
		FLinearColor(0.32f, 0.315f, 0.305f),
		FLinearColor(0.49f, 0.485f, 0.47f),
		100.0f,
		BuildErr);
	UpgradeConcreteMaterialAsset(
		TEXT("/Game/Blender2UE/RoadExtendedKit/Meshes/M_Road_Sidewalk_Concrete.M_Road_Sidewalk_Concrete"),
		TexMicroDetail,
		FLinearColor(0.37f, 0.365f, 0.355f),
		FLinearColor(0.55f, 0.54f, 0.525f),
		60.0f,
		BuildErr);
	UpgradeConcreteMaterialAsset(
		TEXT("/Game/Blender2UE/RoadExtendedKit/Meshes/M_Road_Guardrail_Concrete.M_Road_Guardrail_Concrete"),
		TexMicroDetail,
		FLinearColor(0.35f, 0.345f, 0.34f),
		FLinearColor(0.50f, 0.495f, 0.485f),
		200.0f,
		BuildErr);

	// 信号灯红/黄/绿与行人灯盘真自发光材质升级（含 PerInstanceCustomData 与 bUsedWithInstancedStaticMeshes=true）
	UpgradeAllTrafficSignalLensMaterials(BuildErr);

	const TCHAR* AllKitMeshDirs[] = {
		TEXT("/Game/Blender2UE/RoadKit/Meshes"),
		TEXT("/Game/Blender2UE/RoadExtendedKit/Meshes"),
		TEXT("/Game/Blender2UE/CNRoadGantryAndFenceKit/Meshes"),
		TEXT("/Game/Blender2UE/TrafficSignKit/Meshes"),
		TEXT("/Game/Blender2UE/TrafficLightKit/Meshes"),
		TEXT("/Game/Blender2UE/ModularBuildingKit/Meshes"),
		TEXT("/Game/Blender2UE/StreetPropsAndFoliageKit/Meshes"),
		TEXT("/Game/Blender2UE/ParkAndWaterfrontKit/Meshes"),
		TEXT("/Game/Blender2UE/DioramaBoxKit/Meshes")
	};
	EnsureKitMaterialUsageFlagsAndSave(AllKitMeshDirs, Errors);

	UMaterial* MatAtlasMaster = BuildAtlasPerInstanceMasterMaterial(TexTurnArrow, BuildErr);
	if (!MatAtlasMaster)
	{
		UE_LOG(LogRoadProceduralGen, Error, TEXT("M_Atlas_PerInstance 生成失败: %s"), *BuildErr);
		return 1;
	}

	// 3. 构建 6 个图集材质实例
	auto* MICTurnArrow = CreateAtlasMIC(MatAtlasMaster, TEXT("MI_Road_TurnArrow_Atlas"), TexTurnArrow, 4.0f, 4.0f, 0.0f, 0.0f, BuildErr);
	auto* MICLaneNumber = CreateAtlasMIC(MatAtlasMaster, TEXT("MI_Road_LaneNumber_Atlas"), TexLaneNumber, 4.0f, 4.0f, 0.0f, 0.0f, BuildErr);
	auto* MICSpecialMarks = CreateAtlasMIC(MatAtlasMaster, TEXT("MI_Road_SpecialMarks_Atlas"), TexSpecialMarks, 2.0f, 2.0f, 0.0f, 0.0f, BuildErr);
	auto* MICOverheadSigns = CreateAtlasMIC(MatAtlasMaster, TEXT("MI_CN_OverheadLaneSigns_Atlas"), TexOverheadSigns, 4.0f, 4.0f, 1.0f, 0.1f, BuildErr);
	auto* MICVariableLED = CreateAtlasMIC(MatAtlasMaster, TEXT("MI_CN_VariableLaneLED_Atlas"), TexVariableLED, 4.0f, 2.0f, 1.0f, 2.2f, BuildErr);
	auto* MICSignalLens = CreateAtlasMIC(MatAtlasMaster, TEXT("MI_TL_Lens_Emissive"), TexSignalFaces, 4.0f, 4.0f, 1.0f, 3.5f, BuildErr);
	auto* MICTrafficSigns = CreateAtlasMIC(MatAtlasMaster, TEXT("MI_TrafficSigns_CN_Atlas"), TexTrafficSigns, 4.0f, 4.0f, 0.0f, 0.0f, BuildErr);

	if (!MICTurnArrow || !MICLaneNumber || !MICSpecialMarks || !MICOverheadSigns || !MICVariableLED || !MICSignalLens || !MICTrafficSigns)
	{
		UE_LOG(LogRoadProceduralGen, Error, TEXT("图集材质实例生成失败: %s"), *BuildErr);
		return 1;
	}

	// 4. 构建并填充默认 URoadProceduralStyleDataAsset (/Game/Blender2UE/RoadProcedural/DA_RoadProceduralStyle_CN)
	const FString DAPackagePath = FString::Printf(TEXT("%s/DA_RoadProceduralStyle_CN"), RoadProceduralBasePath);
	UPackage* DAPkg = CreatePackage(*DAPackagePath);
	DAPkg->FullyLoad();

	URoadProceduralStyleDataAsset* StyleDA = NewObject<URoadProceduralStyleDataAsset>(
		DAPkg,
		TEXT("DA_RoadProceduralStyle_CN"),
		RF_Public | RF_Standalone);

	// L1 路基与高架
	StyleDA->BaseMesh.AsphaltStrip_1m = SMAsphalt;
	StyleDA->BaseMesh.Curb_1m = LoadRequiredAsset<UStaticMesh>(TEXT("/Game/Blender2UE/RoadKit/Meshes/SM_Road_Curb_1m.SM_Road_Curb_1m"), Errors);
	StyleDA->BaseMesh.Sidewalk_1m = LoadRequiredAsset<UStaticMesh>(TEXT("/Game/Blender2UE/RoadKit/Meshes/SM_Road_Sidewalk_1m.SM_Road_Sidewalk_1m"), Errors);
	StyleDA->BaseMesh.CurbEndCap = LoadRequiredAsset<UStaticMesh>(TEXT("/Game/Blender2UE/RoadKit/Meshes/SM_Road_CurbEndCap.SM_Road_CurbEndCap"), Errors);
	StyleDA->BaseMesh.SidewalkRamp_CurbCut = LoadRequiredAsset<UStaticMesh>(TEXT("/Game/Blender2UE/RoadExtendedKit/Meshes/SM_Road_SidewalkRamp_CurbCut.SM_Road_SidewalkRamp_CurbCut"), Errors);
	StyleDA->BaseMesh.ElevatedDeck_1m = LoadRequiredAsset<UStaticMesh>(TEXT("/Game/Blender2UE/RoadKit/Meshes/SM_Road_ElevatedDeck_1m.SM_Road_ElevatedDeck_1m"), Errors);
	StyleDA->BaseMesh.ElevatedGuardrail_1m = LoadRequiredAsset<UStaticMesh>(TEXT("/Game/Blender2UE/RoadKit/Meshes/SM_Road_ElevatedGuardrail_1m.SM_Road_ElevatedGuardrail_1m"), Errors);
	StyleDA->BaseMesh.ElevatedRampWall_1m = LoadRequiredAsset<UStaticMesh>(TEXT("/Game/Blender2UE/RoadExtendedKit/Meshes/SM_Road_ElevatedRampWall_1m.SM_Road_ElevatedRampWall_1m"), Errors);
	StyleDA->BaseMesh.BridgePier = LoadRequiredAsset<UStaticMesh>(TEXT("/Game/Blender2UE/RoadKit/Meshes/SM_Road_BridgePier.SM_Road_BridgePier"), Errors);
	StyleDA->BaseMesh.SteelBridgeTruss_10m = LoadRequiredAsset<UStaticMesh>(TEXT("/Game/Blender2UE/RoadExtendedKit/Meshes/SM_Road_SteelBridgeTruss_10m.SM_Road_SteelBridgeTruss_10m"), Errors);
	StyleDA->BaseMesh.GoreIsland = LoadRequiredAsset<UStaticMesh>(TEXT("/Game/Blender2UE/RoadExtendedKit/Meshes/SM_Road_GoreIsland.SM_Road_GoreIsland"), Errors);
	StyleDA->BaseMesh.AsphaltMarkingMaterial = MatAsphaltParam;
	StyleDA->BaseMesh.IntersectionAsphaltMaterial = MatIntersection;

	// L3 路面离散标符
	StyleDA->SurfaceMarkings.TurnArrowQuad = LoadRequiredAsset<UStaticMesh>(TEXT("/Game/Blender2UE/RoadKit/Meshes/SM_Road_TurnArrowQuad.SM_Road_TurnArrowQuad"), Errors);
	StyleDA->SurfaceMarkings.LaneNumberQuad = LoadRequiredAsset<UStaticMesh>(TEXT("/Game/Blender2UE/RoadKit/Meshes/SM_Road_LaneNumberQuad.SM_Road_LaneNumberQuad"), Errors);
	StyleDA->SurfaceMarkings.CrosswalkBar = LoadRequiredAsset<UStaticMesh>(TEXT("/Game/Blender2UE/RoadKit/Meshes/SM_Road_CrosswalkBar.SM_Road_CrosswalkBar"), Errors);
	StyleDA->SurfaceMarkings.WaitBoxDash_1m = LoadRequiredAsset<UStaticMesh>(TEXT("/Game/Blender2UE/RoadExtendedKit/Meshes/SM_Road_WaitBoxDash_1m.SM_Road_WaitBoxDash_1m"), Errors);
	StyleDA->SurfaceMarkings.WaitBoxStopLine = LoadRequiredAsset<UStaticMesh>(TEXT("/Game/Blender2UE/RoadExtendedKit/Meshes/SM_Road_WaitBoxStopLine.SM_Road_WaitBoxStopLine"), Errors);
	StyleDA->SurfaceMarkings.BusLaneMarkQuad = LoadRequiredAsset<UStaticMesh>(TEXT("/Game/Blender2UE/RoadExtendedKit/Meshes/SM_Road_BusLaneMarkQuad.SM_Road_BusLaneMarkQuad"), Errors);
	StyleDA->SurfaceMarkings.VariableLaneSawtooth_1m = LoadRequiredAsset<UStaticMesh>(TEXT("/Game/Blender2UE/CNRoadGantryAndFenceKit/Meshes/SM_CN_VariableLaneSawtooth_1m.SM_CN_VariableLaneSawtooth_1m"), Errors);
	StyleDA->SurfaceMarkings.TurnArrowMaterial = MICTurnArrow;
	StyleDA->SurfaceMarkings.LaneNumberMaterial = MICLaneNumber;
	StyleDA->SurfaceMarkings.SpecialMarksMaterial = MICSpecialMarks;

	// L3 中国路口设施
	StyleDA->CNFacilities.MedianFence_2m = LoadRequiredAsset<UStaticMesh>(TEXT("/Game/Blender2UE/CNRoadGantryAndFenceKit/Meshes/SM_CN_MedianFence_2m.SM_CN_MedianFence_2m"), Errors);
	StyleDA->CNFacilities.MedianFence_EndCap = LoadRequiredAsset<UStaticMesh>(TEXT("/Game/Blender2UE/CNRoadGantryAndFenceKit/Meshes/SM_CN_MedianFence_EndCap.SM_CN_MedianFence_EndCap"), Errors);
	StyleDA->CNFacilities.SidewalkFence_2m = LoadRequiredAsset<UStaticMesh>(TEXT("/Game/Blender2UE/CNRoadGantryAndFenceKit/Meshes/SM_CN_SidewalkFence_2m.SM_CN_SidewalkFence_2m"), Errors);
	StyleDA->CNFacilities.GantryPost_6m5 = LoadRequiredAsset<UStaticMesh>(TEXT("/Game/Blender2UE/CNRoadGantryAndFenceKit/Meshes/SM_CN_GantryPost_6m5.SM_CN_GantryPost_6m5"), Errors);
	StyleDA->CNFacilities.GantryCrossbeam_3m5 = LoadRequiredAsset<UStaticMesh>(TEXT("/Game/Blender2UE/CNRoadGantryAndFenceKit/Meshes/SM_CN_GantryCrossbeam_3m5.SM_CN_GantryCrossbeam_3m5"), Errors);
	StyleDA->CNFacilities.GantryBracket_EndCap = LoadRequiredAsset<UStaticMesh>(TEXT("/Game/Blender2UE/CNRoadGantryAndFenceKit/Meshes/SM_CN_GantryBracket_EndCap.SM_CN_GantryBracket_EndCap"), Errors);
	StyleDA->CNFacilities.LaneSign_Static = LoadRequiredAsset<UStaticMesh>(TEXT("/Game/Blender2UE/CNRoadGantryAndFenceKit/Meshes/SM_CN_LaneSign_Static.SM_CN_LaneSign_Static"), Errors);
	StyleDA->CNFacilities.LaneSign_VariableLED = LoadRequiredAsset<UStaticMesh>(TEXT("/Game/Blender2UE/CNRoadGantryAndFenceKit/Meshes/SM_CN_LaneSign_VariableLED.SM_CN_LaneSign_VariableLED"), Errors);
	StyleDA->CNFacilities.Camera_Enforcement = LoadRequiredAsset<UStaticMesh>(TEXT("/Game/Blender2UE/CNRoadGantryAndFenceKit/Meshes/SM_CN_Camera_Enforcement.SM_CN_Camera_Enforcement"), Errors);
	StyleDA->CNFacilities.Camera_StrobeLight = LoadRequiredAsset<UStaticMesh>(TEXT("/Game/Blender2UE/CNRoadGantryAndFenceKit/Meshes/SM_CN_Camera_StrobeLight.SM_CN_Camera_StrobeLight"), Errors);
	StyleDA->CNFacilities.Camera_DomePTZ = LoadRequiredAsset<UStaticMesh>(TEXT("/Game/Blender2UE/CNRoadGantryAndFenceKit/Meshes/SM_CN_Camera_DomePTZ.SM_CN_Camera_DomePTZ"), Errors);
	StyleDA->CNFacilities.SignalCantileverPole_6m = LoadRequiredAsset<UStaticMesh>(TEXT("/Game/Blender2UE/TrafficLightKit/Meshes/SM_TL_CN_CantileverPole_6m.SM_TL_CN_CantileverPole_6m"), Errors);
	StyleDA->CNFacilities.SignalAuxPole_3m5 = LoadRequiredAsset<UStaticMesh>(TEXT("/Game/Blender2UE/TrafficLightKit/Meshes/SM_TL_CN_AuxPole_3m5.SM_TL_CN_AuxPole_3m5"), Errors);
	StyleDA->CNFacilities.SignalVehHead_Horiz3 = LoadRequiredAsset<UStaticMesh>(TEXT("/Game/Blender2UE/TrafficLightKit/Meshes/SM_TL_CN_Head_Horizontal3.SM_TL_CN_Head_Horizontal3"), Errors);
	StyleDA->CNFacilities.SignalVehHead_Vert3 = LoadRequiredAsset<UStaticMesh>(TEXT("/Game/Blender2UE/TrafficLightKit/Meshes/SM_TL_CN_Head_Vertical3.SM_TL_CN_Head_Vertical3"), Errors);
	StyleDA->CNFacilities.SignalCountdownBox = LoadRequiredAsset<UStaticMesh>(TEXT("/Game/Blender2UE/TrafficLightKit/Meshes/SM_TL_CN_CountdownBox.SM_TL_CN_CountdownBox"), Errors);
	StyleDA->CNFacilities.SignalPedHead_Vert2 = LoadRequiredAsset<UStaticMesh>(TEXT("/Game/Blender2UE/TrafficLightKit/Meshes/SM_TL_CN_PedestrianHead.SM_TL_CN_PedestrianHead"), Errors);
	StyleDA->CNFacilities.RoadsideSignPole_2m8 = LoadRequiredAsset<UStaticMesh>(TEXT("/Game/Blender2UE/TrafficSignKit/Meshes/SM_Sign_Pole_2m8.SM_Sign_Pole_2m8"), Errors);
	StyleDA->CNFacilities.RoadsideSignPlate_Circle = LoadRequiredAsset<UStaticMesh>(TEXT("/Game/Blender2UE/TrafficSignKit/Meshes/SM_Sign_Circle_60cm.SM_Sign_Circle_60cm"), Errors);
	StyleDA->CNFacilities.RoadsideSignPlate_Rect = LoadRequiredAsset<UStaticMesh>(TEXT("/Game/Blender2UE/TrafficSignKit/Meshes/SM_Sign_Rect_60x80.SM_Sign_Rect_60x80"), Errors);
	StyleDA->CNFacilities.OverheadLaneSignMaterial = MICOverheadSigns;
	StyleDA->CNFacilities.VariableLaneLEDMaterial = MICVariableLED;
	StyleDA->CNFacilities.SignalLensMaterial = MICSignalLens;
	StyleDA->CNFacilities.TrafficSignsCNMaterial = MICTrafficSigns;
	StyleDA->LayoutParams.bGlobalEnableMedianFence = true;

	// L4 沿路建筑与街景模组绑定
	StyleDA->RoadsideDistrict.Res_WallPlain_4m = LoadRequiredAsset<UStaticMesh>(TEXT("/Game/Blender2UE/ModularBuildingKit/Meshes/SM_MBK_Res_WallPlain_4m.SM_MBK_Res_WallPlain_4m"), Errors);
	StyleDA->RoadsideDistrict.Res_WallWindow_4m = LoadRequiredAsset<UStaticMesh>(TEXT("/Game/Blender2UE/ModularBuildingKit/Meshes/SM_MBK_Res_WallWindow_4m.SM_MBK_Res_WallWindow_4m"), Errors);
	StyleDA->RoadsideDistrict.Res_WallDoorPorch_4m = LoadRequiredAsset<UStaticMesh>(TEXT("/Game/Blender2UE/ModularBuildingKit/Meshes/SM_MBK_Res_WallDoorPorch_4m.SM_MBK_Res_WallDoorPorch_4m"), Errors);
	StyleDA->RoadsideDistrict.Res_WallGarage_4m = LoadRequiredAsset<UStaticMesh>(TEXT("/Game/Blender2UE/ModularBuildingKit/Meshes/SM_MBK_Res_WallGarage_4m.SM_MBK_Res_WallGarage_4m"), Errors);
	StyleDA->RoadsideDistrict.Res_CornerPillar_3m = LoadRequiredAsset<UStaticMesh>(TEXT("/Game/Blender2UE/ModularBuildingKit/Meshes/SM_MBK_Res_CornerPillar_3m.SM_MBK_Res_CornerPillar_3m"), Errors);
	StyleDA->RoadsideDistrict.Res_RoofGable_4m = LoadRequiredAsset<UStaticMesh>(TEXT("/Game/Blender2UE/ModularBuildingKit/Meshes/SM_MBK_Res_RoofGable_4m.SM_MBK_Res_RoofGable_4m"), Errors);
	StyleDA->RoadsideDistrict.Res_RoofHipCorner_4m = LoadRequiredAsset<UStaticMesh>(TEXT("/Game/Blender2UE/ModularBuildingKit/Meshes/SM_MBK_Res_RoofHipCorner_4m.SM_MBK_Res_RoofHipCorner_4m"), Errors);
	StyleDA->RoadsideDistrict.Res_FenceYard_4m = LoadRequiredAsset<UStaticMesh>(TEXT("/Game/Blender2UE/ModularBuildingKit/Meshes/SM_MBK_Res_FenceYard_4m.SM_MBK_Res_FenceYard_4m"), Errors);

	StyleDA->RoadsideDistrict.Com_Shopfront_4m = LoadRequiredAsset<UStaticMesh>(TEXT("/Game/Blender2UE/ModularBuildingKit/Meshes/SM_MBK_Com_Shopfront_4m.SM_MBK_Com_Shopfront_4m"), Errors);
	StyleDA->RoadsideDistrict.Com_ShopCorner_4m = LoadRequiredAsset<UStaticMesh>(TEXT("/Game/Blender2UE/ModularBuildingKit/Meshes/SM_MBK_Com_ShopCorner_4m.SM_MBK_Com_ShopCorner_4m"), Errors);
	StyleDA->RoadsideDistrict.Com_AwningStriped_4m = LoadRequiredAsset<UStaticMesh>(TEXT("/Game/Blender2UE/ModularBuildingKit/Meshes/SM_MBK_Com_AwningStriped_4m.SM_MBK_Com_AwningStriped_4m"), Errors);
	StyleDA->RoadsideDistrict.Com_UpperFloor_4m = LoadRequiredAsset<UStaticMesh>(TEXT("/Game/Blender2UE/ModularBuildingKit/Meshes/SM_MBK_Com_UpperFloor_4m.SM_MBK_Com_UpperFloor_4m"), Errors);
	StyleDA->RoadsideDistrict.Com_ParapetRoof_4m = LoadRequiredAsset<UStaticMesh>(TEXT("/Game/Blender2UE/ModularBuildingKit/Meshes/SM_MBK_Com_ParapetRoof_4m.SM_MBK_Com_ParapetRoof_4m"), Errors);
	StyleDA->RoadsideDistrict.Com_RoofHVAC = LoadRequiredAsset<UStaticMesh>(TEXT("/Game/Blender2UE/ModularBuildingKit/Meshes/SM_MBK_Com_RoofHVAC.SM_MBK_Com_RoofHVAC"), Errors);
	StyleDA->RoadsideDistrict.Com_SignBlade = LoadRequiredAsset<UStaticMesh>(TEXT("/Game/Blender2UE/ModularBuildingKit/Meshes/SM_MBK_Com_SignBlade.SM_MBK_Com_SignBlade"), Errors);
	StyleDA->RoadsideDistrict.Com_BalconyRail_4m = LoadRequiredAsset<UStaticMesh>(TEXT("/Game/Blender2UE/ModularBuildingKit/Meshes/SM_MBK_Com_BalconyRail_4m.SM_MBK_Com_BalconyRail_4m"), Errors);

	StyleDA->RoadsideDistrict.Ind_WallCorrugated_4m = LoadRequiredAsset<UStaticMesh>(TEXT("/Game/Blender2UE/ModularBuildingKit/Meshes/SM_MBK_Ind_WallCorrugated_4m.SM_MBK_Ind_WallCorrugated_4m"), Errors);
	StyleDA->RoadsideDistrict.Ind_LoadingBay_4m = LoadRequiredAsset<UStaticMesh>(TEXT("/Game/Blender2UE/ModularBuildingKit/Meshes/SM_MBK_Ind_LoadingBay_4m.SM_MBK_Ind_LoadingBay_4m"), Errors);
	StyleDA->RoadsideDistrict.Ind_SawtoothRoof_4m = LoadRequiredAsset<UStaticMesh>(TEXT("/Game/Blender2UE/ModularBuildingKit/Meshes/SM_MBK_Ind_SawtoothRoof_4m.SM_MBK_Ind_SawtoothRoof_4m"), Errors);
	StyleDA->RoadsideDistrict.Ind_StorageTank = LoadRequiredAsset<UStaticMesh>(TEXT("/Game/Blender2UE/ModularBuildingKit/Meshes/SM_MBK_Ind_StorageTank.SM_MBK_Ind_StorageTank"), Errors);
	StyleDA->RoadsideDistrict.Ind_ShippingContainer_6m = LoadRequiredAsset<UStaticMesh>(TEXT("/Game/Blender2UE/ParkAndWaterfrontKit/Meshes/SM_Ind_ShippingContainer_6m.SM_Ind_ShippingContainer_6m"), Errors);

	StyleDA->RoadsideDistrict.Civic_ApartmentBlock_8x8 = LoadRequiredAsset<UStaticMesh>(TEXT("/Game/Blender2UE/ModularBuildingKit/Meshes/SM_MBK_Civic_ApartmentBlock_8x8.SM_MBK_Civic_ApartmentBlock_8x8"), Errors);
	StyleDA->RoadsideDistrict.Civic_HospitalCanopy = LoadRequiredAsset<UStaticMesh>(TEXT("/Game/Blender2UE/ModularBuildingKit/Meshes/SM_MBK_Civic_HospitalCanopy.SM_MBK_Civic_HospitalCanopy"), Errors);
	StyleDA->RoadsideDistrict.Civic_SchoolGate = LoadRequiredAsset<UStaticMesh>(TEXT("/Game/Blender2UE/ModularBuildingKit/Meshes/SM_MBK_Civic_SchoolGate.SM_MBK_Civic_SchoolGate"), Errors);
	StyleDA->RoadsideDistrict.Park_Gazebo = LoadRequiredAsset<UStaticMesh>(TEXT("/Game/Blender2UE/ParkAndWaterfrontKit/Meshes/SM_Park_Gazebo.SM_Park_Gazebo"), Errors);
	StyleDA->RoadsideDistrict.Park_Fountain = LoadRequiredAsset<UStaticMesh>(TEXT("/Game/Blender2UE/ParkAndWaterfrontKit/Meshes/SM_Park_Fountain.SM_Park_Fountain"), Errors);
	StyleDA->RoadsideDistrict.Park_PicnicTable = LoadRequiredAsset<UStaticMesh>(TEXT("/Game/Blender2UE/ParkAndWaterfrontKit/Meshes/SM_Park_PicnicTable.SM_Park_PicnicTable"), Errors);
	StyleDA->RoadsideDistrict.Plot_Grass_10x10 = LoadRequiredAsset<UStaticMesh>(TEXT("/Game/Blender2UE/DioramaBoxKit/Meshes/SM_Diorama_PlotGrass_10x10.SM_Diorama_PlotGrass_10x10"), Errors);
	StyleDA->RoadsideDistrict.Plot_Plaza_10x10 = LoadRequiredAsset<UStaticMesh>(TEXT("/Game/Blender2UE/DioramaBoxKit/Meshes/SM_Diorama_PlotPlaza_10x10.SM_Diorama_PlotPlaza_10x10"), Errors);

	if (UStaticMesh* CSLamp = LoadObject<UStaticMesh>(nullptr, TEXT("/Game/Prop/Kit_StreetLamp_D/Mesh/SM_StreetLamp_D.SM_StreetLamp_D")))
	{
		StyleDA->RoadsideDistrict.Prop_StreetLamp_Single = CSLamp;
	}
	else if (UStaticMesh* CSLampC = LoadObject<UStaticMesh>(nullptr, TEXT("/Game/Prop/Kit_StreetLamp_C/Mesh/streetLampC.streetLampC")))
	{
		StyleDA->RoadsideDistrict.Prop_StreetLamp_Single = CSLampC;
	}
	else
	{
		StyleDA->RoadsideDistrict.Prop_StreetLamp_Single = LoadRequiredAsset<UStaticMesh>(TEXT("/Game/Blender2UE/StreetPropsAndFoliageKit/Meshes/SM_Prop_StreetLamp_Single.SM_Prop_StreetLamp_Single"), Errors);
	}
	StyleDA->RoadsideDistrict.Prop_BusShelter = LoadRequiredAsset<UStaticMesh>(TEXT("/Game/Blender2UE/StreetPropsAndFoliageKit/Meshes/SM_Prop_BusShelter.SM_Prop_BusShelter"), Errors);
	if (UStaticMesh* CSBench = LoadObject<UStaticMesh>(nullptr, TEXT("/Game/Prop/Kit_bench_RR/mesh/SM_street_bench.SM_street_bench")))
	{
		StyleDA->RoadsideDistrict.Prop_Bench = CSBench;
	}
	else
	{
		StyleDA->RoadsideDistrict.Prop_Bench = LoadRequiredAsset<UStaticMesh>(TEXT("/Game/Blender2UE/StreetPropsAndFoliageKit/Meshes/SM_Prop_Bench.SM_Prop_Bench"), Errors);
	}
	if (UStaticMesh* CSTrash = LoadObject<UStaticMesh>(nullptr, TEXT("/Game/Prop/Kit_Trashcan_A/Mesh/SM_Trashcan_A_01.SM_Trashcan_A_01")))
	{
		StyleDA->RoadsideDistrict.Prop_TrashBin = CSTrash;
	}
	else
	{
		StyleDA->RoadsideDistrict.Prop_TrashBin = LoadRequiredAsset<UStaticMesh>(TEXT("/Game/Blender2UE/StreetPropsAndFoliageKit/Meshes/SM_Prop_TrashBin.SM_Prop_TrashBin"), Errors);
	}
	StyleDA->RoadsideDistrict.Prop_FireHydrant = LoadRequiredAsset<UStaticMesh>(TEXT("/Game/Blender2UE/StreetPropsAndFoliageKit/Meshes/SM_Prop_FireHydrant.SM_Prop_FireHydrant"), Errors);
	StyleDA->RoadsideDistrict.Prop_TreeBase = LoadObject<UStaticMesh>(nullptr, TEXT("/Game/Prop/Kit_TreeBase_A/Mesh/SM_TreeBase_SquareGrill_A.SM_TreeBase_SquareGrill_A"));
	if (UStaticMesh* CSMaple = LoadObject<UStaticMesh>(nullptr, TEXT("/Game/Prop/Kit_Tree_Maple_Sugar/Mesh/Tree_Maple_A.Tree_Maple_A")))
	{
		StyleDA->RoadsideDistrict.Foliage_StreetTree_Round = CSMaple;
	}
	else
	{
		StyleDA->RoadsideDistrict.Foliage_StreetTree_Round = LoadRequiredAsset<UStaticMesh>(TEXT("/Game/Blender2UE/StreetPropsAndFoliageKit/Meshes/SM_Foliage_StreetTree_Round.SM_Foliage_StreetTree_Round"), Errors);
	}
	StyleDA->RoadsideDistrict.Foliage_StreetTree_Secondary = LoadObject<UStaticMesh>(nullptr, TEXT("/Game/Prop/Kit_Tree_Alder/Mesh/Tree_Alder_A.Tree_Alder_A"));
	StyleDA->RoadsideDistrict.Foliage_PalmTree_WestCoast = LoadRequiredAsset<UStaticMesh>(TEXT("/Game/Blender2UE/StreetPropsAndFoliageKit/Meshes/SM_Foliage_PalmTree_WestCoast.SM_Foliage_PalmTree_WestCoast"), Errors);
	StyleDA->RoadsideDistrict.Foliage_Hedge_2m = LoadRequiredAsset<UStaticMesh>(TEXT("/Game/Blender2UE/StreetPropsAndFoliageKit/Meshes/SM_Foliage_Hedge_2m.SM_Foliage_Hedge_2m"), Errors);
	StyleDA->RoadsideDistrict.Foliage_PlanterBush = LoadRequiredAsset<UStaticMesh>(TEXT("/Game/Blender2UE/StreetPropsAndFoliageKit/Meshes/SM_Foliage_PlanterBush.SM_Foliage_PlanterBush"), Errors);

	// 同步修复 SM_CN_LaneSign_Static / SM_CN_LaneSign_VariableLED 的 Slot 1 材质槽并消除断链编译告警
	if (UStaticMesh* StaticSignMesh = StyleDA->CNFacilities.LaneSign_Static.Get())
	{
		TArray<FStaticMaterial>& Mats = StaticSignMesh->GetStaticMaterials();
		if (Mats.IsValidIndex(1))
		{
			Mats[1].MaterialInterface = MICOverheadSigns;
			StaticSignMesh->PostEditChange();
			StaticSignMesh->MarkPackageDirty();
			SaveGeneratedPackage(StaticSignMesh, BuildErr);
		}
	}
	if (UStaticMesh* VarSignMesh = StyleDA->CNFacilities.LaneSign_VariableLED.Get())
	{
		TArray<FStaticMaterial>& Mats = VarSignMesh->GetStaticMaterials();
		if (Mats.IsValidIndex(1))
		{
			Mats[1].MaterialInterface = MICVariableLED;
			VarSignMesh->PostEditChange();
			VarSignMesh->MarkPackageDirty();
			SaveGeneratedPackage(VarSignMesh, BuildErr);
		}
	}
	if (UMaterial* BrokenSignMat = LoadObject<UMaterial>(nullptr, TEXT("/Game/Blender2UE/CNRoadGantryAndFenceKit/Meshes/M_CN_LaneSign_Atlas.M_CN_LaneSign_Atlas")))
	{
		ResetExistingMaterialGraph(BrokenSignMat);
		BrokenSignMat->bUsedWithInstancedStaticMeshes = true;
		auto* TexExpr = AddMatExpr<UMaterialExpressionTextureSampleParameter2D>(BrokenSignMat, -300, 0);
		TexExpr->ParameterName = TEXT("AtlasTexture");
		TexExpr->Texture = TexOverheadSigns;
		TexExpr->SamplerType = UMaterialExpressionTextureBase::GetSamplerTypeForTexture(TexOverheadSigns);
		BrokenSignMat->GetEditorOnlyData()->BaseColor.Connect(0, TexExpr);
		CompileAndSaveMaterial(BrokenSignMat, BuildErr);
	}
	if (UMaterial* BrokenVarMat = LoadObject<UMaterial>(nullptr, TEXT("/Game/Blender2UE/CNRoadGantryAndFenceKit/Meshes/M_CN_VariableLED_Atlas.M_CN_VariableLED_Atlas")))
	{
		ResetExistingMaterialGraph(BrokenVarMat);
		BrokenVarMat->bUsedWithInstancedStaticMeshes = true;
		auto* TexExpr = AddMatExpr<UMaterialExpressionTextureSampleParameter2D>(BrokenVarMat, -300, 0);
		TexExpr->ParameterName = TEXT("AtlasTexture");
		TexExpr->Texture = TexVariableLED;
		TexExpr->SamplerType = UMaterialExpressionTextureBase::GetSamplerTypeForTexture(TexVariableLED);
		BrokenVarMat->GetEditorOnlyData()->BaseColor.Connect(0, TexExpr);
		BrokenVarMat->GetEditorOnlyData()->EmissiveColor.Connect(0, TexExpr);
		CompileAndSaveMaterial(BrokenVarMat, BuildErr);
	}

	if (Errors.Num() > 0)
	{
		for (const FString& Err : Errors)
		{
			UE_LOG(LogRoadProceduralGen, Error, TEXT("%s"), *Err);
		}
		return 1;
	}

	StyleDA->PostEditChange();
	StyleDA->MarkPackageDirty();
	FAssetRegistryModule::AssetCreated(StyleDA);

	if (!SaveGeneratedPackage(StyleDA, BuildErr))
	{
		UE_LOG(LogRoadProceduralGen, Error, TEXT("DA_RoadProceduralStyle_CN 保存失败: %s"), *BuildErr);
		return 1;
	}

	if (!CreateOrUpdateGeneratorBlueprint(StyleDA, BuildErr))
	{
		UE_LOG(LogRoadProceduralGen, Error, TEXT("BP_RoadProceduralGenerator 生成失败: %s"), *BuildErr);
		return 1;
	}

	UE_LOG(LogRoadProceduralGen, Log,
		TEXT("=== Phase 0/资产修复完成：已校验厘米尺度 + 写实沥青/水泥/混凝土/信号灯材质 + 7图集MIC + DA_RoadProceduralStyle_CN + BP_RoadProceduralGenerator (bInvertV=%s) ==="),
		bInvertV ? TEXT("true") : TEXT("false"));
	return 0;
}

#else

int32 URoadProceduralAssetsBuilderCommandlet::Main(const FString& Params)
{
	return 1;
}

#endif // WITH_EDITOR
