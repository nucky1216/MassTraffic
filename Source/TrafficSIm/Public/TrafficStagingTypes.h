// Copyright Epic Games, Inc. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "Math/Float16.h"
#include "TrafficODTypes.h"
#include "VehicleKinematicsFragment.h"
#include "TrafficStagingTypes.generated.h"

namespace TrafficVehicleVisualUtil
{
	/** 基于种子、车辆编号与车型下标生成确定性车漆色阶 [0.06..0.94]（严格 > 0 避免材质回退到随机 PerInstanceRandom） */
	FORCEINLINE float ComputeDeterministicPaintFraction(const int32 Seed, const int32 VehicleRunId, const int32 VehicleTypeIndex)
	{
		const uint32 Hash = HashCombine(
			HashCombine(static_cast<uint32>(Seed), static_cast<uint32>(VehicleRunId * 2654435761u)),
			static_cast<uint32>((VehicleTypeIndex + 1) * 2246822519u));
		const float Normalized = static_cast<float>(Hash & 0xFFFFu) / 65535.0f;
		return 0.06f + Normalized * 0.88f;
	}

	/**
	 * 对齐 Content/Vehicle/Material/MaterialFunction/MF_UnpackTrafficVehicleInstanceCustomData.uasset：
	 * - 低 16 bit：FFloat16(RandomFraction)（f16tof32 解包，>0 时锁定车漆颜色）
	 * - 高 16 bit：车灯位掩码（bit 4=左刹车灯, bit 5=右刹车灯, bit 0..3=示宽灯 等）
	 */
	FORCEINLINE float PackMassTrafficCustomDataParam1(const float PaintRandomFraction, const uint16 LightFlags = 0u)
	{
		const float SafeFraction = FMath::Clamp(PaintRandomFraction, 0.04f, 0.96f);
		const FFloat16 HalfVal(SafeFraction);
		const uint32 PackedBits = static_cast<uint32>(HalfVal.Encoded) | (static_cast<uint32>(LightFlags) << 16);
		float PackedFloat = 0.0f;
		FMemory::Memcpy(&PackedFloat, &PackedBits, sizeof(float));
		return PackedFloat;
	}

	/** 解包低 16 bit 固定车漆色阶（供自动化测试自证） */
	FORCEINLINE float UnpackPaintFractionFromCustomDataParam1(const float PackedFloat)
	{
		uint32 PackedBits = 0u;
		FMemory::Memcpy(&PackedBits, &PackedFloat, sizeof(uint32));
		FFloat16 HalfVal;
		HalfVal.Encoded = static_cast<uint16>(PackedBits & 0xFFFFu);
		return HalfVal.GetFloat();
	}
}

/** 路面预置车辆在当前/草稿车道规则下的导航状态 */
UENUM(BlueprintType)
enum class EPreplacedVehicleRouteStatus : uint8
{
	/** 当前所在车道可按原导航正常前往目标出口 */
	OnRoute       UMETA(DisplayName = "正常按导航行驶"),
	/** 玩家改道导致当前车道无法去原目标，但可按新箭头驶入其他出口（被迫偏离导航，计扣分） */
	ForcedDetour  UMETA(DisplayName = "将被迫偏离导航"),
	/** 当前车道已彻底无任何出向连接，将在停止线断路受阻 */
	BrokenDeadEnd UMETA(DisplayName = "前方断路受阻")
};

class UMassEntityConfigAsset;
class UMaterialInterface;
class UStaticMesh;
class UTexture2D;

/** 车辆面向发车台与读题系统的行为角色分类 */
UENUM(BlueprintType)
enum class ETrafficVehicleRole : uint8
{
	StandardCommuter   UMETA(DisplayName = "常规通勤车"),
	PlayerHero         UMETA(DisplayName = "主角通勤车"),
	SlowHeavyTruck     UMETA(DisplayName = "龟速重卡/慢车"),
	AggressiveCutter   UMETA(DisplayName = "爱变道加塞车"),
	YellowLightRunner  UMETA(DisplayName = "抢黄灯激进车"),
	EmergencyAmbulance UMETA(DisplayName = "紧急救护车")
};

/** 3D 发车台展示布局模式 */
UENUM(BlueprintType)
enum class EStagingDockDisplayMode : uint8
{
	/** 编辑态默认：按车型原型归并展示（主角独占 C 位 + 各类代表车 + xN 数量标） */
	SummaryRoster     UMETA(DisplayName = "阵容归并预览"),
	/** 按真实排班时间序展示即将发出的前 K 辆车 */
	LiveDispatchQueue UMETA(DisplayName = "实时发车顺序队列")
};

/** 切入运行态后 3D 发车台的行为策略 */
UENUM(BlueprintType)
enum class EStagingDockRuntimeMode : uint8
{
	/** 运行态保留发车台并随发车游标实时滚动递补（发完后自动平滑收起） */
	LiveDispatchQueue UMETA(DisplayName = "运行态实时滚动队列"),
	/** 切入运行态后 0.4s 向外滑收淡出（纯实景模式） */
	FadeOutOnRun      UMETA(DisplayName = "运行态淡出隐藏"),
	/** 运行态仅保留主角尚未发车的那一座发车台，主角发车后平滑收起 */
	HeroGateOnly      UMETA(DisplayName = "仅保留主角待发口")
};

/** 主角通勤车全生命周期位置状态（驱动 3D 信标 / 屏外雷达 / 顶栏胶囊 / F 键运镜单一真源） */
UENUM(BlueprintType)
enum class EHeroVehicleLocationState : uint8
{
	NotConfigured        UMETA(DisplayName = "未启用主角车"),
	WaitingOnStagingDock UMETA(DisplayName = "发车台待发中"),
	DelayedAtBlockedGate UMETA(DisplayName = "发车口拥堵顺延"),
	ActiveOnRoadNetwork  UMETA(DisplayName = "路网在途行驶"),
	ArrivedAtTarget      UMETA(DisplayName = "已抵达目标出口"),
	DetouredWrongExit    UMETA(DisplayName = "偏离公司出口失败"),
	BrokenRoute          UMETA(DisplayName = "断路受阻停滞"),
	Deadlocked           UMETA(DisplayName = "死锁滞留"),
	Crashed              UMETA(DisplayName = "发生碰撞事故")
};

/** 车型面向发车台与待发队列 UI 的展示元数据（并行挂载在 UTrafficSimulationConfig 中，不破坏旧资产） */
USTRUCT(BlueprintType)
struct TRAFFICSIM_API FTrafficVehicleDisplayMeta
{
	GENERATED_BODY()

	/** 对应的车型 Mass 资产（软引用斩断硬依赖链；为空时按数组下标回退匹配 VehicleTypes） */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "TrafficSim|Display", meta = (DisplayName = "对应车型资产"))
	TSoftObjectPtr<UMassEntityConfigAsset> EntityConfig;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "TrafficSim|Display", meta = (DisplayName = "车型行为角色"))
	ETrafficVehicleRole VehicleRole = ETrafficVehicleRole::StandardCommuter;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "TrafficSim|Display", meta = (DisplayName = "中文显示名"))
	FText DisplayName;

	/** 鼠标悬停发车台代表车时显示的一句话习性/反制提示 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "TrafficSim|Display", meta = (DisplayName = "悬停习性提示"))
	FText BehaviorTooltip;

	/** 左侧队列抽屉中展示的车型图标（软引用按需加载） */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "TrafficSim|Display", meta = (DisplayName = "车型列表图标"))
	TSoftObjectPtr<UTexture2D> ListIcon;

	/** 车型在队列与角标中的主题色 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "TrafficSim|Display", meta = (DisplayName = "车型角标色"))
	FLinearColor BadgeColor = FLinearColor(0.24f, 0.56f, 0.92f, 1.0f);
};

/** 运行时从 MassEntityConfigAsset 提取缓存的路线 C 完整预览网格（车身 + 独立四轮挂载点） */
struct TRAFFICSIM_API FTrafficVehiclePreviewMeshDesc
{
	TWeakObjectPtr<UStaticMesh> BodyMesh;
	TArray<TWeakObjectPtr<UMaterialInterface>> BodyMaterialOverrides;
	FTransform BodyTransformOffset = FTransform::Identity;

	/** 来自 UVehicleKinematicsTrait；若存在独立轮系则同步实例化 4 轮，避免渲染悬空无轮车身 */
	TWeakObjectPtr<UStaticMesh> WheelMesh;
	TArray<FVehicleWheelMount> WheelMounts;
	float BaseWheelRadiusCm = 33.0f;
	float BaseWheelWidthCm = 22.0f;

	float VehicleLengthCm = 450.0f;
	float VehicleWidthCm = 190.0f;
	float VehicleHeightCm = 155.0f;

	bool HasSeparateWheels() const { return WheelMesh.IsValid() && !WheelMounts.IsEmpty(); }
	bool IsValid() const { return BodyMesh.IsValid(); }
};

/** 某个发车台队列中的单辆待发车只读视图项 */
USTRUCT(BlueprintType)
struct TRAFFICSIM_API FTrafficUpcomingVehicleEntry
{
	GENERATED_BODY()

	UPROPERTY(BlueprintReadOnly, Category = "TrafficSim|Staging", meta = (DisplayName = "车辆运行编号"))
	int32 VehicleRunId = INDEX_NONE;

	UPROPERTY(BlueprintReadOnly, Category = "TrafficSim|Staging", meta = (DisplayName = "是否主角通勤车"))
	bool bIsPlayerHeroVehicle = false;

	UPROPERTY(BlueprintReadOnly, Category = "TrafficSim|Staging", meta = (DisplayName = "车型下标"))
	int32 VehicleTypeIndex = 0;

	UPROPERTY(BlueprintReadOnly, Category = "TrafficSim|Staging", meta = (DisplayName = "车型角色"))
	ETrafficVehicleRole VehicleRole = ETrafficVehicleRole::StandardCommuter;

	UPROPERTY(BlueprintReadOnly, Category = "TrafficSim|Staging", meta = (DisplayName = "车型显示名"))
	FText VehicleDisplayName;

	UPROPERTY(BlueprintReadOnly, Category = "TrafficSim|Staging", meta = (DisplayName = "起点入口标识"))
	FName OriginGateId = NAME_None;

	UPROPERTY(BlueprintReadOnly, Category = "TrafficSim|Staging", meta = (DisplayName = "目标出口标识"))
	FName TargetGateId = NAME_None;

	UPROPERTY(BlueprintReadOnly, Category = "TrafficSim|Staging", meta = (DisplayName = "目标出口名称"))
	FText TargetGateDisplayName;

	UPROPERTY(BlueprintReadOnly, Category = "TrafficSim|Staging", meta = (DisplayName = "目标出口色标"))
	FLinearColor TargetAccentColor = FLinearColor::White;

	/** 预定发车逻辑时刻（秒） */
	UPROPERTY(BlueprintReadOnly, Category = "TrafficSim|Staging", meta = (DisplayName = "预定发车时刻(秒)"))
	float ScheduledSpawnTime = 0.0f;

	/** 距离预定发车剩余秒数（<=0 表示已到点，正等待发车或入口拥堵顺延） */
	UPROPERTY(BlueprintReadOnly, Category = "TrafficSim|Staging", meta = (DisplayName = "距发车剩余秒数"))
	float SecondsUntilSpawn = 0.0f;

	/** 在当前发车台剩余待发队列中的 1-based 排位（1 = 下一辆马上发出） */
	UPROPERTY(BlueprintReadOnly, Category = "TrafficSim|Staging", meta = (DisplayName = "本口排队位次"))
	int32 QueuePositionInGate = 1;

	/** 是否因红框入口排队溢回、净空不足而卡口顺延 */
	UPROPERTY(BlueprintReadOnly, Category = "TrafficSim|Staging", meta = (DisplayName = "是否入口拥堵顺延"))
	bool bDelayedByCongestion = false;

	/** 是否直接预置停放在红框固定段真实路面上（点击开始运行 t=0 瞬间原地无缝起步） */
	UPROPERTY(BlueprintReadOnly, Category = "TrafficSim|Staging", meta = (DisplayName = "是否预置在红框路面"))
	bool bPreplacedOnFixedTrunk = false;

	/** 预分配的红框入口车道索引（用于发车台按车道列精准对齐及实际发车优先沿该车道驶入） */
	UPROPERTY(BlueprintReadOnly, Category = "TrafficSim|Staging", meta = (DisplayName = "对应入口车道索引"))
	int32 AssignedEntryLaneIndex = INDEX_NONE;

	/** 在 EntryLaneAnchors 中的有序车道列下标 [0 .. EntryLaneCount-1] */
	UPROPERTY(BlueprintReadOnly, Category = "TrafficSim|Staging", meta = (DisplayName = "对应发车车道列"))
	int32 AssignedEntryColumnIndex = 0;

	/** 若 bPreplacedOnFixedTrunk 为 true，停放在该红框入口车道上的精确沿线距离（cm） */
	UPROPERTY(BlueprintReadOnly, Category = "TrafficSim|Staging", meta = (DisplayName = "红框预置沿线距离(cm)"))
	float PreplacedDistanceAlongLane = 0.0f;

	/** 红框预置停放的精确世界坐标与朝向（已沿曲线采样，编辑态直接按 1:1 实车摆放） */
	UPROPERTY(BlueprintReadOnly, Category = "TrafficSim|Staging", meta = (DisplayName = "红框预置世界坐标"))
	FVector PreplacedWorldLocation = FVector::ZeroVector;

	UPROPERTY(BlueprintReadOnly, Category = "TrafficSim|Staging", meta = (DisplayName = "红框预置世界朝向"))
	FRotator PreplacedWorldRotation = FRotator::ZeroRotator;

	/** 预置车辆实际停放的车道索引（在红框/过渡/蓝框多段路段中精确记录当前停靠段） */
	UPROPERTY(BlueprintReadOnly, Category = "TrafficSim|Staging", meta = (DisplayName = "预置停靠车道索引"))
	int32 PreplacedLaneIndex = INDEX_NONE;

	/** 该车锁定车漆色阶（与运行态 Mass 实车 100% 同步） */
	UPROPERTY(BlueprintReadOnly, Category = "TrafficSim|Staging", meta = (DisplayName = "固定车漆色阶"))
	float PaintRandomFraction = 0.5f;

	/** 编辑态当前车道配置下，该预置车是否仍能按原导航去往目标出口 */
	UPROPERTY(BlueprintReadOnly, Category = "TrafficSim|Staging", meta = (DisplayName = "当前车道导航状态"))
	EPreplacedVehicleRouteStatus PreplacedRouteStatus = EPreplacedVehicleRouteStatus::OnRoute;

	/** 偏航或断路时的面向玩家说明文案 */
	UPROPERTY(BlueprintReadOnly, Category = "TrafficSim|Staging", meta = (DisplayName = "导航状态说明"))
	FText PreplacedRouteHintText;
};

/** 编辑态归并阵容中的一组车型代表统计 */
USTRUCT(BlueprintType)
struct TRAFFICSIM_API FTrafficStagingRosterGroup
{
	GENERATED_BODY()

	UPROPERTY(BlueprintReadOnly, Category = "TrafficSim|Staging", meta = (DisplayName = "车型下标"))
	int32 VehicleTypeIndex = 0;

	UPROPERTY(BlueprintReadOnly, Category = "TrafficSim|Staging", meta = (DisplayName = "车型角色"))
	ETrafficVehicleRole VehicleRole = ETrafficVehicleRole::StandardCommuter;

	UPROPERTY(BlueprintReadOnly, Category = "TrafficSim|Staging", meta = (DisplayName = "是否主角组"))
	bool bIsHeroGroup = false;

	UPROPERTY(BlueprintReadOnly, Category = "TrafficSim|Staging", meta = (DisplayName = "车型显示名"))
	FText VehicleDisplayName;

	UPROPERTY(BlueprintReadOnly, Category = "TrafficSim|Staging", meta = (DisplayName = "悬停习性提示"))
	FText BehaviorTooltip;

	UPROPERTY(BlueprintReadOnly, Category = "TrafficSim|Staging", meta = (DisplayName = "计划总数"))
	int32 TotalCount = 0;

	UPROPERTY(BlueprintReadOnly, Category = "TrafficSim|Staging", meta = (DisplayName = "剩余待发数"))
	int32 RemainingCount = 0;

	/** 按目标需求量降序排列的前 3 个目标出口色标 */
	UPROPERTY(BlueprintReadOnly, Category = "TrafficSim|Staging", meta = (DisplayName = "主要目标出口色标"))
	TArray<FLinearColor> TopTargetAccentColors;

	UPROPERTY(BlueprintReadOnly, Category = "TrafficSim|Staging", meta = (DisplayName = "最早发车时刻(秒)"))
	float EarliestSpawnTime = 0.0f;
};

/** 单个发车台去往各目标出口的统计与草稿断路预检结果 */
USTRUCT(BlueprintType)
struct TRAFFICSIM_API FTrafficGateTargetDemandSummary
{
	GENERATED_BODY()

	UPROPERTY(BlueprintReadOnly, Category = "TrafficSim|Staging", meta = (DisplayName = "目标出口标识"))
	FName TargetGateId = NAME_None;

	UPROPERTY(BlueprintReadOnly, Category = "TrafficSim|Staging", meta = (DisplayName = "目标出口名称"))
	FText TargetDisplayName;

	UPROPERTY(BlueprintReadOnly, Category = "TrafficSim|Staging", meta = (DisplayName = "目标出口色标"))
	FLinearColor AccentColor = FLinearColor::White;

	UPROPERTY(BlueprintReadOnly, Category = "TrafficSim|Staging", meta = (DisplayName = "目标出口坐标"))
	FVector TargetAnchorLocation = FVector::ZeroVector;

	UPROPERTY(BlueprintReadOnly, Category = "TrafficSim|Staging", meta = (DisplayName = "总车辆数"))
	int32 TotalCount = 0;

	UPROPERTY(BlueprintReadOnly, Category = "TrafficSim|Staging", meta = (DisplayName = "剩余待发数"))
	int32 RemainingCount = 0;

	/** 该目标出口是否包含主角通勤车 */
	UPROPERTY(BlueprintReadOnly, Category = "TrafficSim|Staging", meta = (DisplayName = "是否为主角目标"))
	bool bContainsHeroTarget = false;

	/** 当前活动或编辑草稿下，从本起点入口是否连通至该目标出口 */
	UPROPERTY(BlueprintReadOnly, Category = "TrafficSim|Staging", meta = (DisplayName = "当前草稿是否连通"))
	bool bReachableInCurrentDraft = true;
};

/** 单个外围红框发车台的完整只读视图快照（3D 发车台与队列抽屉 UI 共用唯一真源） */
USTRUCT(BlueprintType)
struct TRAFFICSIM_API FTrafficGateDispatchQueueSnapshot
{
	GENERATED_BODY()

	UPROPERTY(BlueprintReadOnly, Category = "TrafficSim|Staging", meta = (DisplayName = "出入口索引"))
	int32 GateIndex = INDEX_NONE;

	UPROPERTY(BlueprintReadOnly, Category = "TrafficSim|Staging", meta = (DisplayName = "出入口标识"))
	FName GateId = NAME_None;

	UPROPERTY(BlueprintReadOnly, Category = "TrafficSim|Staging", meta = (DisplayName = "显示名称"))
	FText DisplayName;

	UPROPERTY(BlueprintReadOnly, Category = "TrafficSim|Staging", meta = (DisplayName = "入口辨识色"))
	FLinearColor AccentColor = FLinearColor::White;

	UPROPERTY(BlueprintReadOnly, Category = "TrafficSim|Staging", meta = (DisplayName = "红框外缘锚点坐标"))
	FVector AnchorLocation = FVector::ZeroVector;

	/** 仅进口道半幅的外缘中心世界坐标（发车台横向仅覆盖进口道，绝不跨到对向出口道） */
	UPROPERTY(BlueprintReadOnly, Category = "TrafficSim|Staging", meta = (DisplayName = "进口道半幅中心坐标"))
	FVector EntryHalfAnchorLocation = FVector::ZeroVector;

	/** 仅进口道半幅的物理总宽（cm） */
	UPROPERTY(BlueprintReadOnly, Category = "TrafficSim|Staging", meta = (DisplayName = "进口道半幅宽度(cm)"))
	float EntryHalfWidthCm = 700.0f;

	UPROPERTY(BlueprintReadOnly, Category = "TrafficSim|Staging", meta = (DisplayName = "车辆驶入方向"))
	FVector InwardDirection = FVector::ForwardVector;

	UPROPERTY(BlueprintReadOnly, Category = "TrafficSim|Staging", meta = (DisplayName = "横断面右向"))
	FVector CrossSectionRight = FVector::RightVector;

	UPROPERTY(BlueprintReadOnly, Category = "TrafficSim|Staging", meta = (DisplayName = "红框断面总宽(cm)"))
	float RoadSectionWidthCm = 1400.0f;

	UPROPERTY(BlueprintReadOnly, Category = "TrafficSim|Staging", meta = (DisplayName = "入口车道数量"))
	int32 EntryLaneCount = 0;

	/** 各条红框入口车道的有序精确几何锚点（供 3D 发车台按每条车道中心线精准列队） */
	UPROPERTY(BlueprintReadOnly, Category = "TrafficSim|Staging", meta = (DisplayName = "入口车道几何锚点"))
	TArray<FTrafficGateEntryLaneAnchor> EntryLaneAnchors;

	/** 本发车口预置停放在真实路面上的初始早高峰车数 */
	UPROPERTY(BlueprintReadOnly, Category = "TrafficSim|Staging", meta = (DisplayName = "路面预置车数"))
	int32 PreplacedOnRoadCount = 0;

	/** 本口当前路面预置车中，因玩家改道将被迫偏离导航的车辆数 */
	UPROPERTY(BlueprintReadOnly, Category = "TrafficSim|Staging", meta = (DisplayName = "预估偏航车辆数"))
	int32 ForcedDetourPreviewCount = 0;

	/** 位于可视前排队列之外时，用于编辑态仍能看见主角在对应车道排队的主角独立条目 */
	UPROPERTY(BlueprintReadOnly, Category = "TrafficSim|Staging", meta = (DisplayName = "是否包含尾显主角条目"))
	bool bHasHeroTailPreviewEntry = false;

	UPROPERTY(BlueprintReadOnly, Category = "TrafficSim|Staging", meta = (DisplayName = "主角所属车道排队条目"))
	FTrafficUpcomingVehicleEntry HeroTailPreviewEntry;

	UPROPERTY(BlueprintReadOnly, Category = "TrafficSim|Staging", meta = (DisplayName = "计划发车总数"))
	int32 TotalScheduledCount = 0;

	UPROPERTY(BlueprintReadOnly, Category = "TrafficSim|Staging", meta = (DisplayName = "已发车数"))
	int32 DispatchedCount = 0;

	UPROPERTY(BlueprintReadOnly, Category = "TrafficSim|Staging", meta = (DisplayName = "剩余待发数"))
	int32 RemainingCount = 0;

	/** 队首待发车是否因入口净空不足而顺延卡口 */
	UPROPERTY(BlueprintReadOnly, Category = "TrafficSim|Staging", meta = (DisplayName = "入口是否拥堵卡口"))
	bool bHeadDelayedByCongestion = false;

	/** 主角通勤车是否由本发车台发出 */
	UPROPERTY(BlueprintReadOnly, Category = "TrafficSim|Staging", meta = (DisplayName = "是否含主角通勤车"))
	bool bOwnsHeroVehicle = false;

	/** 若主角尚未发出，在本口剩余队列中的 1-based 排位（已发出或不属于本口为 INDEX_NONE） */
	UPROPERTY(BlueprintReadOnly, Category = "TrafficSim|Staging", meta = (DisplayName = "主角在本口排队位次"))
	int32 HeroQueuePositionInGate = INDEX_NONE;

	UPROPERTY(BlueprintReadOnly, Category = "TrafficSim|Staging", meta = (DisplayName = "主角距发车秒数"))
	float HeroCountdownSeconds = -1.0f;

	/** 按发车先后顺序排列的接下来待发车辆列表 */
	UPROPERTY(BlueprintReadOnly, Category = "TrafficSim|Staging", meta = (DisplayName = "接下来待发车辆"))
	TArray<FTrafficUpcomingVehicleEntry> UpcomingVehicles;

	/** 编辑态归并阵容分组 */
	UPROPERTY(BlueprintReadOnly, Category = "TrafficSim|Staging", meta = (DisplayName = "车型归并阵容"))
	TArray<FTrafficStagingRosterGroup> RosterGroups;

	/** 各目标出口分布及草稿断路预检 */
	UPROPERTY(BlueprintReadOnly, Category = "TrafficSim|Staging", meta = (DisplayName = "去向汇总与可达性"))
	TArray<FTrafficGateTargetDemandSummary> TargetSummaries;

	bool HasAnyBrokenTargetRoute() const
	{
		for (const FTrafficGateTargetDemandSummary& Summary : TargetSummaries)
		{
			if (Summary.RemainingCount > 0 && !Summary.bReachableInCurrentDraft)
			{
				return true;
			}
		}
		return false;
	}
};

/** 主角通勤车全周期实时追踪快照（3D 信标 + 屏外雷达 + 顶栏胶囊 + F 键运镜唯一真源） */
USTRUCT(BlueprintType)
struct TRAFFICSIM_API FHeroVehicleTrackingSnapshot
{
	GENERATED_BODY()

	UPROPERTY(BlueprintReadOnly, Category = "TrafficSim|Hero", meta = (DisplayName = "当前位置状态"))
	EHeroVehicleLocationState LocationState = EHeroVehicleLocationState::NotConfigured;

	UPROPERTY(BlueprintReadOnly, Category = "TrafficSim|Hero", meta = (DisplayName = "车辆运行编号"))
	int32 VehicleRunId = INDEX_NONE;

	UPROPERTY(BlueprintReadOnly, Category = "TrafficSim|Hero", meta = (DisplayName = "车辆ID"))
	FName VehID = NAME_None;

	UPROPERTY(BlueprintReadOnly, Category = "TrafficSim|Hero", meta = (DisplayName = "主角显示名"))
	FText DisplayName;

	UPROPERTY(BlueprintReadOnly, Category = "TrafficSim|Hero", meta = (DisplayName = "主角标识色"))
	FLinearColor HeroAccentColor = FLinearColor(0.96f, 0.65f, 0.14f, 1.0f);

	UPROPERTY(BlueprintReadOnly, Category = "TrafficSim|Hero", meta = (DisplayName = "起点入口索引"))
	int32 OriginGateIndex = INDEX_NONE;

	UPROPERTY(BlueprintReadOnly, Category = "TrafficSim|Hero", meta = (DisplayName = "起点入口标识"))
	FName OriginGateId = NAME_None;

	UPROPERTY(BlueprintReadOnly, Category = "TrafficSim|Hero", meta = (DisplayName = "起点入口名称"))
	FText OriginGateDisplayName;

	UPROPERTY(BlueprintReadOnly, Category = "TrafficSim|Hero", meta = (DisplayName = "目标出口索引"))
	int32 TargetGateIndex = INDEX_NONE;

	UPROPERTY(BlueprintReadOnly, Category = "TrafficSim|Hero", meta = (DisplayName = "目标出口标识"))
	FName TargetGateId = NAME_None;

	UPROPERTY(BlueprintReadOnly, Category = "TrafficSim|Hero", meta = (DisplayName = "目标出口名称"))
	FText TargetGateDisplayName;

	/** 当前权威世界坐标：待发态=发车台主角槽位坐标；在途态=Mass实体坐标；事故态=CrashActor坐标 */
	UPROPERTY(BlueprintReadOnly, Category = "TrafficSim|Hero", meta = (DisplayName = "当前世界坐标"))
	FVector WorldLocation = FVector::ZeroVector;

	UPROPERTY(BlueprintReadOnly, Category = "TrafficSim|Hero", meta = (DisplayName = "当前世界朝向"))
	FRotator WorldRotation = FRotator::ZeroRotator;

	UPROPERTY(BlueprintReadOnly, Category = "TrafficSim|Hero", meta = (DisplayName = "当前速度(km/h)"))
	float SpeedKmh = 0.0f;

	UPROPERTY(BlueprintReadOnly, Category = "TrafficSim|Hero", meta = (DisplayName = "是否正在等红灯"))
	bool bWaitingForSignal = false;

	UPROPERTY(BlueprintReadOnly, Category = "TrafficSim|Hero", meta = (DisplayName = "是否处于路口内"))
	bool bInIntersection = false;

	UPROPERTY(BlueprintReadOnly, Category = "TrafficSim|Hero", meta = (DisplayName = "是否进入冲刺最终段"))
	bool bOnFinalApproachToTarget = false;

	UPROPERTY(BlueprintReadOnly, Category = "TrafficSim|Hero", meta = (DisplayName = "当前等灯时长(秒)"))
	float CurrentSignalWaitSeconds = 0.0f;

	UPROPERTY(BlueprintReadOnly, Category = "TrafficSim|Hero", meta = (DisplayName = "当前所在车道索引"))
	int32 CurrentLaneIndex = INDEX_NONE;

	UPROPERTY(BlueprintReadOnly, Category = "TrafficSim|Hero", meta = (DisplayName = "当前所在Zone索引"))
	int32 CurrentZoneIndex = INDEX_NONE;

	UPROPERTY(BlueprintReadOnly, Category = "TrafficSim|Hero", meta = (DisplayName = "初始拓扑跳数"))
	int32 InitialHopsToTarget = 0;

	UPROPERTY(BlueprintReadOnly, Category = "TrafficSim|Hero", meta = (DisplayName = "剩余拓扑跳数"))
	int32 RemainingHopsToTarget = 0;

	UPROPERTY(BlueprintReadOnly, Category = "TrafficSim|Hero", meta = (DisplayName = "归一化通勤进度"))
	float NormalizedRouteProgress = 0.0f;

	UPROPERTY(BlueprintReadOnly, Category = "TrafficSim|Hero", meta = (DisplayName = "预定发车时刻(秒)"))
	float ScheduledSpawnTime = 0.0f;

	UPROPERTY(BlueprintReadOnly, Category = "TrafficSim|Hero", meta = (DisplayName = "距发车剩余秒数"))
	float SecondsUntilSpawn = 0.0f;

	UPROPERTY(BlueprintReadOnly, Category = "TrafficSim|Hero", meta = (DisplayName = "在发车台排队位次"))
	int32 QueuePositionInOriginGate = INDEX_NONE;

	/** 面向玩家的一句话实时位置摘要 */
	UPROPERTY(BlueprintReadOnly, Category = "TrafficSim|Hero", meta = (DisplayName = "位置状态摘要"))
	FText LocationBriefText;

	/** 编辑态下主角所在车道是否已因玩家改道无法前往公司目标出口 */
	UPROPERTY(BlueprintReadOnly, Category = "TrafficSim|Hero", meta = (DisplayName = "当前车道是否导致主角偏航"))
	bool bWillDetourInCurrentDraft = false;

	/** 本轮运行中因改道偏离导航的社会车总数（用于顶部提示实时反馈） */
	UPROPERTY(BlueprintReadOnly, Category = "TrafficSim|Hero", meta = (DisplayName = "社会车偏航数"))
	int32 DetouredSocialCount = 0;

	/** 本轮运行中因社会车偏航累计扣除的积分 */
	UPROPERTY(BlueprintReadOnly, Category = "TrafficSim|Hero", meta = (DisplayName = "偏航累计扣分"))
	int32 TotalDetourPenaltyPoints = 0;

	bool HasValidWorldLocation() const
	{
		return LocationState != EHeroVehicleLocationState::NotConfigured;
	}
};

/** 3D 发车台射线拾取槽位标识（供悬停气泡与点击展开队列抽屉使用） */
USTRUCT(BlueprintType)
struct TRAFFICSIM_API FStagingSlotHitIdentity
{
	GENERATED_BODY()

	UPROPERTY(BlueprintReadOnly, Category = "TrafficSim|Staging")
	int32 GateIndex = INDEX_NONE;

	UPROPERTY(BlueprintReadOnly, Category = "TrafficSim|Staging")
	int32 SlotIndex = INDEX_NONE;

	UPROPERTY(BlueprintReadOnly, Category = "TrafficSim|Staging")
	int32 VehicleTypeIndex = 0;

	UPROPERTY(BlueprintReadOnly, Category = "TrafficSim|Staging")
	int32 VehicleRunId = INDEX_NONE;

	UPROPERTY(BlueprintReadOnly, Category = "TrafficSim|Staging")
	bool bIsHeroSlot = false;

	UPROPERTY(BlueprintReadOnly, Category = "TrafficSim|Staging")
	EPreplacedVehicleRouteStatus RouteStatus = EPreplacedVehicleRouteStatus::OnRoute;

	UPROPERTY(BlueprintReadOnly, Category = "TrafficSim|Staging")
	FText TitleText;

	UPROPERTY(BlueprintReadOnly, Category = "TrafficSim|Staging")
	FText TooltipText;

	UPROPERTY(BlueprintReadOnly, Category = "TrafficSim|Staging")
	FVector SlotWorldLocation = FVector::ZeroVector;

	bool IsValid() const { return GateIndex != INDEX_NONE; }
};
