// SPDX-License-Identifier: GPL-3.0-or-later

#include "LuxArea_Flex.h"
#include "LuxMap.h"
#include "physics/FlexArea.h"
#include "resources/FlexConfig.h"

iLuxArea* cLuxAreaLoader_Flex::CreateArea(const tString& asName, int alID, cLuxMap* apMap)
{
	return hplNew(cLuxArea_Flex, (asName, alID, apMap));
}

void cLuxAreaLoader_Flex::LoadVariables(iLuxArea* apArea, cWorld*)
{
	auto* area = static_cast<cLuxArea_Flex*>(apArea);
	area->msFlowBehavior = GetVarString("FlowBehavior", "Geometry");
	if(area->msFlowBehavior != "Outflow" &&
		!FlexConfig::ParseFloat(GetVarString("InitialVelocity", area->msFlowBehavior == "Inflow" ? "1" : "0"), area->mfInitialVelocity, cFlexArea::MaxSpeed))
		area->mfInitialVelocity = -1;

	// The loader is reused even when the next area has no UserVariables element.
	m_mapVars.clear();
}

cLuxArea_Flex::cLuxArea_Flex(const tString& asName, int alID, cLuxMap* apMap)
	: iLuxArea(asName, alID, apMap, eLuxAreaType_Flex)
{
}

cLuxArea_Flex::~cLuxArea_Flex()
{
	if(mbReady) mpBody->RemoveCallback(this);
	SetFlowActive(false);
}

void cLuxArea_Flex::AfterWorldLoad()
{
	// Both XML and save loading set the active flag before the world is ready.
	// Register only after all bodies have claimed their share of the solver.
	if(mbReady) return;
	mpBody->AddCallback(this);
	mbReady = true;
	SetFlowActive(mbActive);
}

void cLuxArea_Flex::OnSetActive(bool abActive)
{
	iLuxArea::OnSetActive(abActive);
	if(mbReady) SetFlowActive(abActive);
}

void cLuxArea_Flex::OnTransformUpdate(iEntity3D* apEntity)
{
	// Scripts can move sources via SetEntityPos. Updating in place preserves
	// inflow timing and does not seed an already filled Geometry area again.
	const cMatrixf& transform = apEntity->GetWorldMatrix();
	if(m_mtxTransform == transform) return;
	m_mtxTransform = transform;
	if(mbActive) SetFlowActive(true);
}

void cLuxArea_Flex::SetFlowActive(bool abActive)
{
	if(abActive)
	{
		cFlexArea area;
		area.mvSize = mvSize;
		area.mtxTransform = m_mtxTransform;
		area.mfInitialVelocity = mfInitialVelocity;
		if(!ParseFlexFlowBehavior(msFlowBehavior, area.mBehavior) || !area.IsValid())
		{
			Warning("Ignoring invalid FleX area '%s' (FlowBehavior='%s', InitialVelocity=%g).\n",
				msName.c_str(), msFlowBehavior.c_str(), mfInitialVelocity);
		}
		else if(mpMap->GetPhysicsWorld()->SetFlexArea(mlID, area))
		{
			mbRegistered = true;
			return;
		}
		else
			Warning("Could not register FleX area '%s'.\n", msName.c_str());
	}

	if(mbRegistered)
	{
		mpMap->GetPhysicsWorld()->RemoveFlexArea(mlID);
		mbRegistered = false;
	}
}

// Save the source definition and inherited active state. Fluid remains transient.
kBeginSerialize(cLuxArea_Flex_SaveData, iLuxArea_SaveData)
kSerializeVar(msFlowBehavior, eSerializeType_String)
kSerializeVar(mfInitialVelocity, eSerializeType_Float32)
kEndSerialize()

iLuxArea* cLuxArea_Flex_SaveData::CreateArea(cLuxMap* apMap)
{
	return hplNew(cLuxArea_Flex, (msName, mlID, apMap));
}

iLuxEntity_SaveData* cLuxArea_Flex::CreateSaveData()
{
	return hplNew(cLuxArea_Flex_SaveData, ());
}

void cLuxArea_Flex::SaveToSaveData(iLuxEntity_SaveData* apSaveData)
{
	iLuxArea::SaveToSaveData(apSaveData);
	auto* data = static_cast<cLuxArea_Flex_SaveData*>(apSaveData);
	kCopyToVar(data, msFlowBehavior);
	kCopyToVar(data, mfInitialVelocity);
}

void cLuxArea_Flex::LoadFromSaveData(iLuxEntity_SaveData* apSaveData)
{
	iLuxArea::LoadFromSaveData(apSaveData);
	auto* data = static_cast<cLuxArea_Flex_SaveData*>(apSaveData);
	kCopyFromVar(data, msFlowBehavior);
	kCopyFromVar(data, mfInitialVelocity);
}
