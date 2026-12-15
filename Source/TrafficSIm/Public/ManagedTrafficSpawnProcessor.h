#pragma once

#include "CoreMinimal.h"
#include "MassProcessor.h"
#include "ManagedTrafficSpawnProcessor.generated.h"

class UTrafficSimSubsystem;

/**
 * 轻量托管发车处理器（替代 AMassSpawner 与 FMassSpawnPointFragment 实体）
 */
UCLASS()
class TRAFFICSIM_API UManagedTrafficSpawnProcessor : public UMassProcessor
{
	GENERATED_BODY()

public:
	UManagedTrafficSpawnProcessor();
	virtual bool ShouldAllowQueryBasedPruning(const bool bRuntimeMode = true) const override { return false; }

protected:
	virtual void ConfigureQueries() override;
	virtual void Initialize(UObject& Owner) override;
	virtual void Execute(FMassEntityManager& EntityManager, FMassExecutionContext& Context) override;

private:
	UPROPERTY(Transient)
	TObjectPtr<UTrafficSimSubsystem> TrafficSimSubsystem = nullptr;
};
