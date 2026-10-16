// Fill out your copyright notice in the Description page of Project Settings.

#pragma once

#include "CoreMinimal.h"
#include "SceneManagement.h"

class ULineBatchComponent;

/**
 * 把 FPrimitiveDrawInterface 的调用转发到 ULineBatchComponent，
 * 让 ZoneGraph 那批只接受 PDI 的绘制工具能在 scene proxy 之外复用。
 *
 * 这里处理了 LineBatch 路径上的两个坑：
 *  - 全部以 LifeTime = 0 写入，语义是"保留到被清理"（batcher 只对剩余生命期 > 0 的线计时）；
 *  - 半透明线被提升为不透明线。绘制 batcher 的调试合成通道用的是 OpaqueAndMasked 过滤，
 *    半透明线会被整条丢掉，而且在那条路径上 alpha 本来也没有意义。
 */
class TRAFFICSIM_API FZGVisualizeLinePDI : public FPrimitiveDrawInterface
{
public:
	FZGVisualizeLinePDI(ULineBatchComponent* InLineBatch, uint32 InBatchID, uint8 InDepthPriorityOffset = 0, float InWorldZOffset = 0.0f)
		: FPrimitiveDrawInterface(nullptr)
		, LineBatch(InLineBatch)
		, BatchID(InBatchID)
		, DepthPriorityOffset(InDepthPriorityOffset)
		, WorldOffset(0.0f, 0.0f, InWorldZOffset)
	{
	}

	void SetBatchID(const uint32 InBatchID) { BatchID = InBatchID; }
	uint32 GetBatchID() const { return BatchID; }
	bool IsReady() const { return LineBatch != nullptr; }

	//~ Begin FPrimitiveDrawInterface Interface
	virtual bool IsHitTesting() override { return false; }
	virtual void SetHitProxy(HHitProxy* HitProxy) override {}
	virtual void RegisterDynamicResource(FDynamicPrimitiveResource* DynamicResource) override {}
	virtual void AddReserveLines(uint8 DepthPriorityGroup, int32 NumLines, bool bDepthBiased = false, bool bThickLines = false) override {}
	virtual void DrawSprite(const FVector& Position, float SizeX, float SizeY, const FTexture* Sprite, const FLinearColor& Color, uint8 DepthPriorityGroup, float U, float UL, float V, float VL, uint8 BlendMode = 1, float OpacityMaskRefVal = .5f) override {}
	virtual void DrawLine(const FVector& Start, const FVector& End, const FLinearColor& Color, uint8 DepthPriorityGroup, float Thickness = 0.0f, float DepthBias = 0.0f, bool bScreenSpace = false) override;
	virtual void DrawTranslucentLine(const FVector& Start, const FVector& End, const FLinearColor& Color, uint8 DepthPriorityGroup, float Thickness = 0.0f, float DepthBias = 0.0f, bool bScreenSpace = false) override;
	virtual void DrawPoint(const FVector& Position, const FLinearColor& Color, float PointSize, uint8 DepthPriorityGroup) override;
	virtual int32 DrawMesh(const FMeshBatch& Mesh) override { return 0; }
	//~ End FPrimitiveDrawInterface Interface

private:
	uint8 ResolveDepthPriority(uint8 DepthPriorityGroup) const;

	/** 不持有。可以为 null（专用服务器），此时所有调用都是空操作。 */
	ULineBatchComponent* LineBatch = nullptr;
	uint32 BatchID = 0;
	uint8 DepthPriorityOffset = 0;
	FVector WorldOffset = FVector::ZeroVector;
};
