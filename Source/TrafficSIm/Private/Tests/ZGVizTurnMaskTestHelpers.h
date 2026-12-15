#pragma once

#include "Components/Button.h"
#include "Components/CheckBox.h"
#include "ZGVisualize/ZGVizLaneRowWidget.h"

namespace UE::TrafficSim::Tests
{
	inline UCheckBox* FindTurnCheckBox(UZGVizLaneRowWidget* Row, const EZoneLaneTurnFlags Flag)
	{
		if (Row == nullptr)
		{
			return nullptr;
		}
		const TCHAR* Name = nullptr;
		switch (Flag)
		{
		case EZoneLaneTurnFlags::Straight: Name = TEXT("StraightCheckBox"); break;
		case EZoneLaneTurnFlags::LeftTurn: Name = TEXT("LeftTurnCheckBox"); break;
		case EZoneLaneTurnFlags::RightTurn: Name = TEXT("RightTurnCheckBox"); break;
		case EZoneLaneTurnFlags::TurnAround: Name = TEXT("TurnAroundCheckBox"); break;
		default: return nullptr;
		}
		return Cast<UCheckBox>(Row->GetWidgetFromName(Name));
	}

	inline void SetCheckBoxAsUser(UCheckBox* CheckBox, const bool bChecked)
	{
		CheckBox->SetIsChecked(bChecked);
		CheckBox->OnCheckStateChanged.Broadcast(bChecked);
	}

	inline int32 GetDisplayedTurnMask(UZGVizLaneRowWidget* Row)
	{
		int32 Mask = 0;
		for (const EZoneLaneTurnFlags Flag : { EZoneLaneTurnFlags::Straight, EZoneLaneTurnFlags::LeftTurn,
			EZoneLaneTurnFlags::RightTurn, EZoneLaneTurnFlags::TurnAround })
		{
			const UCheckBox* CheckBox = FindTurnCheckBox(Row, Flag);
			if (CheckBox == nullptr)
			{
				return INDEX_NONE;
			}
			if (CheckBox->IsChecked())
			{
				Mask |= static_cast<int32>(Flag);
			}
		}
		return Mask;
	}

	inline bool SetTurnMaskAsUser(UZGVizLaneRowWidget* Row, const int32 Mask)
	{
		if (Row == nullptr || !FSlotInfor::IsValidTurnMask(Mask) || GetDisplayedTurnMask(Row) == INDEX_NONE)
		{
			return false;
		}
		if (Mask == 0)
		{
			UButton* ClearButton = Cast<UButton>(Row->GetWidgetFromName(TEXT("ClearTurnsButton")));
			if (ClearButton == nullptr)
			{
				return false;
			}
			ClearButton->OnClicked.Broadcast();
			return true;
		}
		for (const EZoneLaneTurnFlags Flag : { EZoneLaneTurnFlags::Straight, EZoneLaneTurnFlags::LeftTurn,
			EZoneLaneTurnFlags::RightTurn, EZoneLaneTurnFlags::TurnAround })
		{
			UCheckBox* CheckBox = FindTurnCheckBox(Row, Flag);
			const bool bChecked = (Mask & static_cast<int32>(Flag)) != 0;
			if (CheckBox->IsChecked() != bChecked)
			{
				SetCheckBoxAsUser(CheckBox, bChecked);
			}
		}
		return true;
	}
}
