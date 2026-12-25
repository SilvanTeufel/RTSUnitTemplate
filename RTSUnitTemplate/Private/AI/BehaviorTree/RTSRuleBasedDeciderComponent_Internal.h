// Copyright 2026 Silvan Teufel / Teufel-Engineering.com All Rights Reserved.

#pragma once

// File-local helpers and console variables of URTSRuleBasedDeciderComponent, shared by its split .cpp files (22.12.2026, moved unchanged;
// static functions -> inline, shared variables -> one definition in RTSRuleBasedDeciderComponent.cpp + extern here).
// Private header: include it after the headers the including .cpp already pulls in.



namespace RTSRuleBasedDeciderComponentDetail {}
using namespace RTSRuleBasedDeciderComponentDetail;


inline int32 GetTagCount(const FGameStateData& GS, ERTSUnitTag Tag)
{
	switch (Tag)
	{
	case ERTSUnitTag::Alt1: return GS.Alt1TagFriendlyUnitCount;
	case ERTSUnitTag::Alt2: return GS.Alt2TagFriendlyUnitCount;
	case ERTSUnitTag::Alt3: return GS.Alt3TagFriendlyUnitCount;
	case ERTSUnitTag::Alt4: return GS.Alt4TagFriendlyUnitCount;
	case ERTSUnitTag::Alt5: return GS.Alt5TagFriendlyUnitCount;
	case ERTSUnitTag::Alt6: return GS.Alt6TagFriendlyUnitCount;

	case ERTSUnitTag::Ctrl1: return GS.Ctrl1TagFriendlyUnitCount;
	case ERTSUnitTag::Ctrl2: return GS.Ctrl2TagFriendlyUnitCount;
	case ERTSUnitTag::Ctrl3: return GS.Ctrl3TagFriendlyUnitCount;
	case ERTSUnitTag::Ctrl4: return GS.Ctrl4TagFriendlyUnitCount;
	case ERTSUnitTag::Ctrl5: return GS.Ctrl5TagFriendlyUnitCount;
	case ERTSUnitTag::Ctrl6: return GS.Ctrl6TagFriendlyUnitCount;

	case ERTSUnitTag::CtrlQ: return GS.CtrlQTagFriendlyUnitCount;
	case ERTSUnitTag::CtrlW: return GS.CtrlWTagFriendlyUnitCount;
	case ERTSUnitTag::CtrlE: return GS.CtrlETagFriendlyUnitCount;
	case ERTSUnitTag::CtrlR: return GS.CtrlRTagFriendlyUnitCount;
	default: break;
	}

	return 0;
}
