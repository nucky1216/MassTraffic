#pragma once

#include "CoreMinimal.h"
#include "Engine/DataAsset.h"
#include "RoadProceduralGen/RoadProceduralGenTypes.h"
#include "RoadProceduralStyleDataAsset.generated.h"

class UMaterialInterface;
class UStaticMesh;

USTRUCT(BlueprintType)
struct TRAFFICSIM_API FRoadBaseMeshStyle
{
	GENERATED_BODY()

	UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category = "RoadBase", meta = (DisplayName = "1米沥青路段切片"))
	TObjectPtr<UStaticMesh> AsphaltStrip_1m;

	UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category = "RoadBase", meta = (DisplayName = "1米路缘石切片"))
	TObjectPtr<UStaticMesh> Curb_1m;

	UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category = "RoadBase", meta = (DisplayName = "1米人行道切片"))
	TObjectPtr<UStaticMesh> Sidewalk_1m;

	UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category = "RoadBase", meta = (DisplayName = "路缘石收口端头"))
	TObjectPtr<UStaticMesh> CurbEndCap;

	UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category = "RoadBase", meta = (DisplayName = "无障碍缘石缓坡"))
	TObjectPtr<UStaticMesh> SidewalkRamp_CurbCut;

	UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category = "RoadBase", meta = (DisplayName = "1米高架箱梁底托"))
	TObjectPtr<UStaticMesh> ElevatedDeck_1m;

	UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category = "RoadBase", meta = (DisplayName = "1米高架混凝土护栏"))
	TObjectPtr<UStaticMesh> ElevatedGuardrail_1m;

	UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category = "RoadBase", meta = (DisplayName = "1米匝道防眩护墙"))
	TObjectPtr<UStaticMesh> ElevatedRampWall_1m;

	UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category = "RoadBase", meta = (DisplayName = "高架花瓶桥墩"))
	TObjectPtr<UStaticMesh> BridgePier;

	UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category = "RoadBase", meta = (DisplayName = "10米华伦式钢桁架桥"))
	TObjectPtr<UStaticMesh> SteelBridgeTruss_10m;

	UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category = "RoadBase", meta = (DisplayName = "分流鼻导流防撞岛"))
	TObjectPtr<UStaticMesh> GoreIsland;

	UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category = "RoadBase", meta = (DisplayName = "路面SDF标线母材质实例"))
	TObjectPtr<UMaterialInterface> AsphaltMarkingMaterial;

	UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category = "RoadBase", meta = (DisplayName = "路口中心纯平沥青材质"))
	TObjectPtr<UMaterialInterface> IntersectionAsphaltMaterial;
};

USTRUCT(BlueprintType)
struct TRAFFICSIM_API FRoadMarkingISMStyle
{
	GENERATED_BODY()

	UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category = "Markings", meta = (DisplayName = "组合转向箭头面片"))
	TObjectPtr<UStaticMesh> TurnArrowQuad;

	UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category = "Markings", meta = (DisplayName = "进口道编号面片"))
	TObjectPtr<UStaticMesh> LaneNumberQuad;

	UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category = "Markings", meta = (DisplayName = "单条斑马线白块"))
	TObjectPtr<UStaticMesh> CrosswalkBar;

	UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category = "Markings", meta = (DisplayName = "待行区1米虚线框"))
	TObjectPtr<UStaticMesh> WaitBoxDash_1m;

	UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category = "Markings", meta = (DisplayName = "待行区末端停止线"))
	TObjectPtr<UStaticMesh> WaitBoxStopLine;

	UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category = "Markings", meta = (DisplayName = "公交专用道地面标识面片"))
	TObjectPtr<UStaticMesh> BusLaneMarkQuad;

	UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category = "Markings", meta = (DisplayName = "可变车道45度锯齿标线面片"))
	TObjectPtr<UStaticMesh> VariableLaneSawtooth_1m;

	UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category = "Markings", meta = (DisplayName = "转向箭头图集材质"))
	TObjectPtr<UMaterialInterface> TurnArrowMaterial;

	UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category = "Markings", meta = (DisplayName = "进口道编号图集材质"))
	TObjectPtr<UMaterialInterface> LaneNumberMaterial;

	UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category = "Markings", meta = (DisplayName = "特殊地面标符图集材质"))
	TObjectPtr<UMaterialInterface> SpecialMarksMaterial;
};

USTRUCT(BlueprintType)
struct TRAFFICSIM_API FCNGantryAndFacilityStyle
{
	GENERATED_BODY()

	UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category = "CNFacility", meta = (DisplayName = "2米白蓝中央隔离护栏"))
	TObjectPtr<UStaticMesh> MedianFence_2m;

	UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category = "CNFacility", meta = (DisplayName = "中央护栏黄黑防撞端头"))
	TObjectPtr<UStaticMesh> MedianFence_EndCap;

	UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category = "CNFacility", meta = (DisplayName = "2米机非与人行隔离栏"))
	TObjectPtr<UStaticMesh> SidewalkFence_2m;

	UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category = "CNFacility", meta = (DisplayName = "6.5米八角门架主立柱"))
	TObjectPtr<UStaticMesh> GantryPost_6m5;

	UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category = "CNFacility", meta = (DisplayName = "3.5米单车道标准横梁"))
	TObjectPtr<UStaticMesh> GantryCrossbeam_3m5;

	UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category = "CNFacility", meta = (DisplayName = "悬臂末端封头帽"))
	TObjectPtr<UStaticMesh> GantryBracket_EndCap;

	UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category = "CNFacility", meta = (DisplayName = "悬臂静态蓝底车道牌"))
	TObjectPtr<UStaticMesh> LaneSign_Static;

	UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category = "CNFacility", meta = (DisplayName = "悬臂可变导向LED屏"))
	TObjectPtr<UStaticMesh> LaneSign_VariableLED;

	UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category = "CNFacility", meta = (DisplayName = "卡口电子警察抓拍枪机"))
	TObjectPtr<UStaticMesh> Camera_Enforcement;

	UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category = "CNFacility", meta = (DisplayName = "电警LED频闪补光灯"))
	TObjectPtr<UStaticMesh> Camera_StrobeLight;

	UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category = "CNFacility", meta = (DisplayName = "360度路口违停球机"))
	TObjectPtr<UStaticMesh> Camera_DomePTZ;

	UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category = "CNFacility", meta = (DisplayName = "6米L型信号灯悬臂杆"))
	TObjectPtr<UStaticMesh> SignalCantileverPole_6m;

	UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category = "CNFacility", meta = (DisplayName = "3.5米辅助信号灯立柱"))
	TObjectPtr<UStaticMesh> SignalAuxPole_3m5;

	UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category = "CNFacility", meta = (DisplayName = "车行横三联信号灯箱"))
	TObjectPtr<UStaticMesh> SignalVehHead_Horiz3;

	UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category = "CNFacility", meta = (DisplayName = "车行竖三联信号灯箱"))
	TObjectPtr<UStaticMesh> SignalVehHead_Vert3;

	UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category = "CNFacility", meta = (DisplayName = "LED信号倒计时器灯箱"))
	TObjectPtr<UStaticMesh> SignalCountdownBox;

	UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category = "CNFacility", meta = (DisplayName = "两联行人信号灯箱"))
	TObjectPtr<UStaticMesh> SignalPedHead_Vert2;

	UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category = "CNFacility", meta = (DisplayName = "2.8米路侧标志立柱"))
	TObjectPtr<UStaticMesh> RoadsideSignPole_2m8;

	UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category = "CNFacility", meta = (DisplayName = "60cm圆形路侧标志牌"))
	TObjectPtr<UStaticMesh> RoadsideSignPlate_Circle;

	UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category = "CNFacility", meta = (DisplayName = "60x80矩形路侧标志牌"))
	TObjectPtr<UStaticMesh> RoadsideSignPlate_Rect;

	UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category = "CNFacility", meta = (DisplayName = "悬臂静态车道牌图集材质"))
	TObjectPtr<UMaterialInterface> OverheadLaneSignMaterial;

	UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category = "CNFacility", meta = (DisplayName = "悬臂可变导向LED图集材质"))
	TObjectPtr<UMaterialInterface> VariableLaneLEDMaterial;

	UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category = "CNFacility", meta = (DisplayName = "信号灯灯盘自发光图集材质"))
	TObjectPtr<UMaterialInterface> SignalLensMaterial;

	UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category = "CNFacility", meta = (DisplayName = "国标路侧交通标志图集材质"))
	TObjectPtr<UMaterialInterface> TrafficSignsCNMaterial;
};

USTRUCT(BlueprintType)
struct TRAFFICSIM_API FModularRealisticBuildingKit
{
	GENERATED_BODY()

	UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category = "RealisticBuilding", meta = (DisplayName = "套件风格标识"))
	FName KitName = NAME_None;

	UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category = "RealisticBuilding", meta = (DisplayName = "首层主墙体变体"))
	TArray<TObjectPtr<UStaticMesh>> L1_Walls;

	UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category = "RealisticBuilding", meta = (DisplayName = "首层入口门厅变体"))
	TArray<TObjectPtr<UStaticMesh>> L1_Entrances;

	UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category = "RealisticBuilding", meta = (DisplayName = "首层外转角"))
	TObjectPtr<UStaticMesh> L1_CornerEx;

	UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category = "RealisticBuilding", meta = (DisplayName = "二层主墙体变体"))
	TArray<TObjectPtr<UStaticMesh>> L2_Walls;

	UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category = "RealisticBuilding", meta = (DisplayName = "二层外转角"))
	TObjectPtr<UStaticMesh> L2_CornerEx;

	UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category = "RealisticBuilding", meta = (DisplayName = "顶层/三层主墙体变体"))
	TArray<TObjectPtr<UStaticMesh>> L3_Walls;

	UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category = "RealisticBuilding", meta = (DisplayName = "顶层/三层外转角"))
	TObjectPtr<UStaticMesh> L3_CornerEx;

	/** 墙片本地沿立面水平延展跨度（cm，未缩放原始尺寸） */
	UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category = "RealisticBuilding|Metrics", meta = (DisplayName = "标准单跨墙宽(cm)", ClampMin = "50.0"))
	float BayWidthCm = 150.0f;

	/** 外转角沿局部 -X 方向延伸臂长（cm，未缩放原始尺寸） */
	UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category = "RealisticBuilding|Metrics", meta = (DisplayName = "外转角-X臂长(cm)", ClampMin = "0.0"))
	float CornerArmXCm = 200.0f;

	/** 外转角沿局部 +Y 方向延伸臂长（cm，未缩放原始尺寸） */
	UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category = "RealisticBuilding|Metrics", meta = (DisplayName = "外转角+Y臂长(cm)", ClampMin = "0.0"))
	float CornerArmYCm = 200.0f;

	/** 各层层高（cm，未缩放原始尺寸） */
	UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category = "RealisticBuilding|Metrics", meta = (DisplayName = "首层原始层高(cm)", ClampMin = "100.0"))
	float L1HeightCm = 500.0f;

	UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category = "RealisticBuilding|Metrics", meta = (DisplayName = "二层原始层高(cm)", ClampMin = "100.0"))
	float L2HeightCm = 400.0f;

	UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category = "RealisticBuilding|Metrics", meta = (DisplayName = "三层/顶层原始层高(cm)", ClampMin = "50.0"))
	float L3HeightCm = 400.0f;

	/** 整体缩放倍率（将高层建筑标准层高收敛至 3.4-3.8m 低矮美式街区尺度） */
	UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category = "RealisticBuilding|Metrics", meta = (DisplayName = "套件统一缩放倍率", ClampMin = "0.3", ClampMax = "1.5"))
	float KitScale = 0.72f;

	/** L3 是否属于顶层女儿墙压顶冠层（若为 true 则在主楼层顶自动加盖一层女儿墙） */
	UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category = "RealisticBuilding|Metrics", meta = (DisplayName = "L3为顶层女儿墙压顶"))
	bool bL3IsParapetCrown = false;

	/** 沿街方向最小/最大墙跨数（不含两端外转角） */
	UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category = "RealisticBuilding|Metrics", meta = (DisplayName = "沿街最小跨数", ClampMin = "0", ClampMax = "12"))
	int32 MinBaysW = 5;

	UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category = "RealisticBuilding|Metrics", meta = (DisplayName = "沿街最大跨数", ClampMin = "0", ClampMax = "12"))
	int32 MaxBaysW = 7;

	/** 建筑进深方向最小/最大墙跨数（不含两端外转角） */
	UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category = "RealisticBuilding|Metrics", meta = (DisplayName = "进深最小跨数", ClampMin = "0", ClampMax = "12"))
	int32 MinBaysD = 3;

	UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category = "RealisticBuilding|Metrics", meta = (DisplayName = "进深最大跨数", ClampMin = "0", ClampMax = "12"))
	int32 MaxBaysD = 4;

	/** 单栋最小与最大推荐层数（严守 AGENTS.md §4 1-3 层低矮街区视线净空红线） */
	UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category = "RealisticBuilding", meta = (DisplayName = "推荐最小层数", ClampMin = "1", ClampMax = "3"))
	int32 MinFloors = 2;

	UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category = "RealisticBuilding", meta = (DisplayName = "推荐最大层数", ClampMin = "1", ClampMax = "3"))
	int32 MaxFloors = 3;

	bool IsValidKit() const
	{
		return L1_Walls.Num() > 0 && L1_Walls[0] != nullptr;
	}
};

USTRUCT(BlueprintType)
struct TRAFFICSIM_API FRoadsideDistrictStyle
{
	GENERATED_BODY()

	// 写实模块化建筑套件（CitySample SF/C、SF/D、NY/A 1-3层低矮街区）
	UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category = "RoadsideDistrict|RealisticCitySample", meta = (DisplayName = "优先使用CitySample写实建筑套件"))
	bool bPreferRealisticCitySampleBuildings = true;

	UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category = "RoadsideDistrict|RealisticCitySample", meta = (DisplayName = "写实住宅街区建筑套件表"))
	TArray<FModularRealisticBuildingKit> RealisticResidentialKits;

	UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category = "RoadsideDistrict|RealisticCitySample", meta = (DisplayName = "写实商业街区建筑套件表"))
	TArray<FModularRealisticBuildingKit> RealisticCommercialKits;

	UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category = "RoadsideDistrict|RealisticCitySample", meta = (DisplayName = "写实工业街区建筑套件表"))
	TArray<FModularRealisticBuildingKit> RealisticIndustrialKits;

	UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category = "RoadsideDistrict|RealisticCitySample", meta = (DisplayName = "写实平屋顶混凝土封板网格(10x10m)"))
	TObjectPtr<UStaticMesh> Roof_FlatCapSlab;

	UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category = "RoadsideDistrict|RealisticCitySample", meta = (DisplayName = "写实平屋顶混凝土封板材质"))
	TObjectPtr<UMaterialInterface> RoofConcreteMaterial;

	UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category = "RoadsideDistrict|RealisticCitySample", meta = (DisplayName = "写实屋顶空调外机"))
	TObjectPtr<UStaticMesh> Roof_ACUnit;

	UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category = "RoadsideDistrict|RealisticCitySample", meta = (DisplayName = "写实屋顶楼梯间"))
	TObjectPtr<UStaticMesh> Roof_DoorStair;

	UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category = "RoadsideDistrict|RealisticCitySample", meta = (DisplayName = "写实屋顶排风管件"))
	TObjectPtr<UStaticMesh> Roof_Exhaust;

	UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category = "RoadsideDistrict|RealisticCitySample", meta = (DisplayName = "写实屋顶女儿墙边框"))
	TObjectPtr<UStaticMesh> Roof_Border;

	// 住宅模组
	UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category = "RoadsideDistrict|Residential", meta = (DisplayName = "住宅实心墙(4m)"))
	TObjectPtr<UStaticMesh> Res_WallPlain_4m;

	UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category = "RoadsideDistrict|Residential", meta = (DisplayName = "住宅带窗墙(4m)"))
	TObjectPtr<UStaticMesh> Res_WallWindow_4m;

	UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category = "RoadsideDistrict|Residential", meta = (DisplayName = "住宅门廊大门(4m)"))
	TObjectPtr<UStaticMesh> Res_WallDoorPorch_4m;

	UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category = "RoadsideDistrict|Residential", meta = (DisplayName = "住宅车库墙(4m)"))
	TObjectPtr<UStaticMesh> Res_WallGarage_4m;

	UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category = "RoadsideDistrict|Residential", meta = (DisplayName = "住宅转角柱(3m)"))
	TObjectPtr<UStaticMesh> Res_CornerPillar_3m;

	UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category = "RoadsideDistrict|Residential", meta = (DisplayName = "住宅红瓦山墙屋顶(4m)"))
	TObjectPtr<UStaticMesh> Res_RoofGable_4m;

	UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category = "RoadsideDistrict|Residential", meta = (DisplayName = "住宅红瓦坡角屋顶(4m)"))
	TObjectPtr<UStaticMesh> Res_RoofHipCorner_4m;

	UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category = "RoadsideDistrict|Residential", meta = (DisplayName = "住宅白栅栏院墙(4m)"))
	TObjectPtr<UStaticMesh> Res_FenceYard_4m;

	// 商业模组
	UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category = "RoadsideDistrict|Commercial", meta = (DisplayName = "商业首层橱窗(4m)"))
	TObjectPtr<UStaticMesh> Com_Shopfront_4m;

	UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category = "RoadsideDistrict|Commercial", meta = (DisplayName = "商业转角柱(4m)"))
	TObjectPtr<UStaticMesh> Com_ShopCorner_4m;

	UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category = "RoadsideDistrict|Commercial", meta = (DisplayName = "商业条纹雨篷(4m)"))
	TObjectPtr<UStaticMesh> Com_AwningStriped_4m;

	UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category = "RoadsideDistrict|Commercial", meta = (DisplayName = "商业上层立面(4m)"))
	TObjectPtr<UStaticMesh> Com_UpperFloor_4m;

	UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category = "RoadsideDistrict|Commercial", meta = (DisplayName = "商业女儿墙平屋顶(4m)"))
	TObjectPtr<UStaticMesh> Com_ParapetRoof_4m;

	UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category = "RoadsideDistrict|Commercial", meta = (DisplayName = "商业屋顶空调外机"))
	TObjectPtr<UStaticMesh> Com_RoofHVAC;

	UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category = "RoadsideDistrict|Commercial", meta = (DisplayName = "商业竖挂灯箱招牌"))
	TObjectPtr<UStaticMesh> Com_SignBlade;

	UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category = "RoadsideDistrict|Commercial", meta = (DisplayName = "商业阳台护栏(4m)"))
	TObjectPtr<UStaticMesh> Com_BalconyRail_4m;

	// 工业模组
	UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category = "RoadsideDistrict|Industrial", meta = (DisplayName = "工业波纹墙(4m)"))
	TObjectPtr<UStaticMesh> Ind_WallCorrugated_4m;

	UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category = "RoadsideDistrict|Industrial", meta = (DisplayName = "工业装卸码头墙(4m)"))
	TObjectPtr<UStaticMesh> Ind_LoadingBay_4m;

	UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category = "RoadsideDistrict|Industrial", meta = (DisplayName = "工业锯齿天窗屋顶(4m)"))
	TObjectPtr<UStaticMesh> Ind_SawtoothRoof_4m;

	UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category = "RoadsideDistrict|Industrial", meta = (DisplayName = "工业大型储罐"))
	TObjectPtr<UStaticMesh> Ind_StorageTank;

	UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category = "RoadsideDistrict|Industrial", meta = (DisplayName = "工业6米集装箱"))
	TObjectPtr<UStaticMesh> Ind_ShippingContainer_6m;

	// 公共地标、公园与地块底板
	UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category = "RoadsideDistrict|CivicAndPark", meta = (DisplayName = "公寓大楼(8x8m)"))
	TObjectPtr<UStaticMesh> Civic_ApartmentBlock_8x8;

	UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category = "RoadsideDistrict|CivicAndPark", meta = (DisplayName = "医院雨篷大门"))
	TObjectPtr<UStaticMesh> Civic_HospitalCanopy;

	UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category = "RoadsideDistrict|CivicAndPark", meta = (DisplayName = "学校大门"))
	TObjectPtr<UStaticMesh> Civic_SchoolGate;

	UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category = "RoadsideDistrict|CivicAndPark", meta = (DisplayName = "公园四角凉亭"))
	TObjectPtr<UStaticMesh> Park_Gazebo;

	UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category = "RoadsideDistrict|CivicAndPark", meta = (DisplayName = "公园喷泉水景"))
	TObjectPtr<UStaticMesh> Park_Fountain;

	UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category = "RoadsideDistrict|CivicAndPark", meta = (DisplayName = "公园野餐木桌"))
	TObjectPtr<UStaticMesh> Park_PicnicTable;

	UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category = "RoadsideDistrict|CivicAndPark", meta = (DisplayName = "草坪地块底板(10x10m)"))
	TObjectPtr<UStaticMesh> Plot_Grass_10x10;

	UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category = "RoadsideDistrict|CivicAndPark", meta = (DisplayName = "硬质广场底板(10x10m)"))
	TObjectPtr<UStaticMesh> Plot_Plaza_10x10;

	// 沿街人行道设施与绿化
	UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category = "RoadsideDistrict|StreetProps", meta = (DisplayName = "单臂路灯"))
	TObjectPtr<UStaticMesh> Prop_StreetLamp_Single;

	UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category = "RoadsideDistrict|StreetProps", meta = (DisplayName = "公交站亭"))
	TObjectPtr<UStaticMesh> Prop_BusShelter;

	UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category = "RoadsideDistrict|StreetProps", meta = (DisplayName = "休息长椅"))
	TObjectPtr<UStaticMesh> Prop_Bench;

	UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category = "RoadsideDistrict|StreetProps", meta = (DisplayName = "分类垃圾箱"))
	TObjectPtr<UStaticMesh> Prop_TrashBin;

	UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category = "RoadsideDistrict|StreetProps", meta = (DisplayName = "消火栓"))
	TObjectPtr<UStaticMesh> Prop_FireHydrant;

	UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category = "RoadsideDistrict|StreetProps", meta = (DisplayName = "行道树树池底座"))
	TObjectPtr<UStaticMesh> Prop_TreeBase;

	UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category = "RoadsideDistrict|Foliage", meta = (DisplayName = "圆形树冠行道树"))
	TObjectPtr<UStaticMesh> Foliage_StreetTree_Round;

	UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category = "RoadsideDistrict|Foliage", meta = (DisplayName = "行道树备用变体"))
	TObjectPtr<UStaticMesh> Foliage_StreetTree_Secondary;

	UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category = "RoadsideDistrict|Foliage", meta = (DisplayName = "西海岸棕榈树"))
	TObjectPtr<UStaticMesh> Foliage_PalmTree_WestCoast;

	UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category = "RoadsideDistrict|Foliage", meta = (DisplayName = "2米绿篱灌木"))
	TObjectPtr<UStaticMesh> Foliage_Hedge_2m;

	UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category = "RoadsideDistrict|Foliage", meta = (DisplayName = "花坛灌木丛"))
	TObjectPtr<UStaticMesh> Foliage_PlanterBush;
};

USTRUCT(BlueprintType)
struct TRAFFICSIM_API FRoadProceduralLayoutParams
{
	GENERATED_BODY()

	UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category = "Layout", meta = (DisplayName = "路段采样步长(cm)", ClampMin = "100.0", ClampMax = "1000.0"))
	float SplineSampleStepCm = 400.0f;

	UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category = "Layout", meta = (DisplayName = "路缘石固定宽度(cm)", ClampMin = "5.0"))
	float CurbWidthCm = 20.0f;

	UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category = "Layout", meta = (DisplayName = "人行道默认宽度(cm)", ClampMin = "50.0"))
	float SidewalkWidthCm = 200.0f;

	UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category = "Layout", meta = (DisplayName = "停止线退让距离(cm)"))
	float StopLineSetbackCm = 350.0f;

	UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category = "Layout", meta = (DisplayName = "斑马线带宽(cm)"))
	float CrosswalkWidthCm = 300.0f;

	UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category = "Layout", meta = (DisplayName = "停止线前实线禁止变道长度(cm)"))
	float SolidApproachLineLengthCm = 2000.0f;

	UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category = "Layout", meta = (DisplayName = "路面标符Z轴防闪烁抬高(cm)"))
	float SurfaceMarkingZOffsetCm = 0.8f;

	UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category = "Layout", meta = (DisplayName = "路口中心底板Z轴防闪烁微偏(cm)"))
	float IntersectionDeckZBiasCm = -0.05f;

	UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category = "Layout", meta = (DisplayName = "路口转角路缘石圆角半径(cm)", ClampMin = "100.0"))
	float IntersectionCornerFilletRadiusCm = 900.0f;

	UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category = "Layout", meta = (DisplayName = "转角路缘石采样步长(cm)", ClampMin = "50.0"))
	float CurbSegmentStepCm = 200.0f;

	UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category = "Layout", meta = (DisplayName = "门架横梁法兰中心高度(cm)"))
	float GantryBeamCenterHeightCm = 620.0f;

	UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category = "Layout", meta = (DisplayName = "悬臂门架距停止线上游距离(cm)"))
	float GantryUpstreamFromStopCm = 2200.0f;

	UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category = "Layout", meta = (DisplayName = "触发悬臂门架的最小单向进口道数"))
	int32 MinForwardLanesForGantry = 2;

	UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category = "Layout", meta = (DisplayName = "高架路段判定高度阈值(cm)"))
	float ElevatedHeightThresholdCm = 300.0f;

	UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category = "Layout", meta = (DisplayName = "高架桥墩纵向间距(cm)", ClampMin = "600.0"))
	float ElevatedPierSpacingCm = 2000.0f;

	UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category = "Layout", meta = (DisplayName = "高架桥墩最小净高(cm)"))
	float MinBridgePierHeightCm = 150.0f;

	UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category = "Layout", meta = (DisplayName = "全局默认开启中国悬臂门架"))
	bool bGlobalEnableCNGantry = false;

	UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category = "Layout", meta = (DisplayName = "全局默认开启白蓝中央护栏"))
	bool bGlobalEnableMedianFence = true;

	UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category = "Layout", meta = (DisplayName = "自动生成国标交通信号灯"))
	bool bEnableTrafficLights = true;

	UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category = "Layout", meta = (DisplayName = "路口信号灯横竖排模式"))
	EProceduralSignalOrientationMode SignalHeadOrientationMode = EProceduralSignalOrientationMode::AutoRandom;

	UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category = "Layout", meta = (DisplayName = "自动挂载信号灯倒计时器"))
	bool bEnableSignalCountdown = true;

	UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category = "Layout", meta = (DisplayName = "倒计时显示阈值秒数(0=全程,>0=末段)", ClampMin = "0", ClampMax = "99"))
	int32 CountdownDisplayThresholdSeconds = 0;

	UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category = "Layout", meta = (DisplayName = "自动生成单行与禁转路侧标志牌"))
	bool bEnableRoadsideSigns = true;

	UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category = "Layout", meta = (DisplayName = "自动生成左转待行区标线"))
	bool bEnableLeftTurnWaitBox = true;

	UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category = "Layout", meta = (DisplayName = "程序化道路启用时收敛调试路段线"))
	bool bConvergeDrawActorLines = true;

	UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category = "Layout|District", meta = (DisplayName = "L4 沿路地块纵向步距(cm)", ClampMin = "800.0"))
	float LotStepSpacingCm = 1200.0f;

	UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category = "Layout|District", meta = (DisplayName = "L4 建筑正面距人行道退让(cm)", ClampMin = "60.0"))
	float BuildingSetbackFromSidewalkCm = 180.0f;

	UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category = "Layout|District", meta = (DisplayName = "L4 沿街路灯纵向间距(cm)", ClampMin = "800.0"))
	float StreetLampSpacingCm = 2000.0f;

	UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category = "Layout|District", meta = (DisplayName = "L4 沿街路灯目标归一化高度(cm)", ClampMin = "250.0", ClampMax = "1400.0"))
	float StreetLampTargetHeightCm = 680.0f;

	UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category = "Layout|District", meta = (DisplayName = "L4 沿街行道树纵向间距(cm)", ClampMin = "600.0"))
	float StreetTreeSpacingCm = 1400.0f;

	UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category = "Layout|District", meta = (DisplayName = "L4 行道树目标归一化高度(cm)", ClampMin = "150.0", ClampMax = "1200.0"))
	float StreetTreeTargetHeightCm = 520.0f;

	UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category = "Layout|District", meta = (DisplayName = "L4 沿街休息长椅纵向间距(cm)", ClampMin = "800.0"))
	float StreetBenchSpacingCm = 1800.0f;
};

UCLASS(BlueprintType)
class TRAFFICSIM_API URoadProceduralStyleDataAsset : public UPrimaryDataAsset
{
	GENERATED_BODY()

public:
	UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category = "Style", meta = (DisplayName = "L1 路基与高架套件"))
	FRoadBaseMeshStyle BaseMesh;

	UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category = "Style", meta = (DisplayName = "L3 路面离散标符套件"))
	FRoadMarkingISMStyle SurfaceMarkings;

	UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category = "Style", meta = (DisplayName = "L3 中国路口门架护栏与信号套件"))
	FCNGantryAndFacilityStyle CNFacilities;

	UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category = "Style", meta = (DisplayName = "L4 沿路建筑与街景模组套件"))
	FRoadsideDistrictStyle RoadsideDistrict;

	UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category = "Style", meta = (DisplayName = "程序化道路几何布局参数"))
	FRoadProceduralLayoutParams LayoutParams;

	virtual FPrimaryAssetId GetPrimaryAssetId() const override
	{
		return FPrimaryAssetId(TEXT("RoadProceduralStyle"), GetFName());
	}
};
