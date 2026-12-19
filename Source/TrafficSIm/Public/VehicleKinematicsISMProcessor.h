#pragma once

#include "CoreMinimal.h"
#include "MassEntityTypes.h"
#include "MassProcessor.h"
#include "VehicleKinematicsISMProcessor.generated.h"

struct FMassInstancedStaticMeshInfo;
struct FMassRepresentationFragment;
struct FMassRepresentationLODFragment;
struct FTransformFragment;
struct FVehicleKinematicsFragment;
struct FVehicleWheelRigSharedFragment;

/**
 * 路线 C：独立车轮 ISM 批量提交处理器。
 * 在 UMassRepresentationProcessor 之后、UMassUpdateISMProcessor 之前于游戏线程运行：
 * - 近景 (LODSignificance < WheelMaxLODSignificance)：为车辆向共享车轮 ISM 批量提交 4 轮精确世界变换与上一帧变换（零 TSR 鬼影）
 * - 中远景 (LODSignificance >= WheelMaxLODSignificance)：停止提交车轮实例（自动回收），车身 ISM 切换为一体整车网格
 */
UCLASS()
class TRAFFICSIM_API UVehicleKinematicsISMProcessor : public UMassProcessor
{
	GENERATED_BODY()

public:
	UVehicleKinematicsISMProcessor();

	/** 单实体车轮 ISM 提交入口（供 Execute 与自动化单元测试共享），返回本次提交的车轮实例数 */
	static int32 SubmitWheelsForEntity(
		FMassEntityHandle EntityHandle,
		FMassInstancedStaticMeshInfo& WheelISMInfo,
		const FMassInstancedStaticMeshInfo* BodyISMInfo,
		const FTransform& FallbackBodyTransform,
		const FMassRepresentationFragment& Representation,
		const FMassRepresentationLODFragment& RepresentationLOD,
		const FVehicleKinematicsFragment& Kinematics,
		const FVehicleWheelRigSharedFragment& WheelRig,
		bool bKinematicsEnabled,
		int32 MaxKinematicsLOD);

protected:
	virtual void ConfigureQueries() override;
	virtual void Execute(FMassEntityManager& EntityManager, FMassExecutionContext& Context) override;

private:
	FMassEntityQuery EntityQuery;
};
