// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include "LuxArea.h"

class cLuxArea_Flex_SaveData : public iLuxArea_SaveData
{
	kSerializableClassInit(cLuxArea_Flex_SaveData)
public:
	iLuxArea* CreateArea(cLuxMap* apMap) override;

	tString msFlowBehavior;
	float mfInitialVelocity = 0;
};

class cLuxArea_Flex : public iLuxArea, private iEntityCallback
{
	friend class cLuxAreaLoader_Flex;
public:
	cLuxArea_Flex(const tString& asName, int alID, cLuxMap* apMap);
	~cLuxArea_Flex() override;

	void AfterWorldLoad() override;

	iLuxEntity_SaveData* CreateSaveData() override;
	void SaveToSaveData(iLuxEntity_SaveData* apSaveData) override;
	void LoadFromSaveData(iLuxEntity_SaveData* apSaveData) override;

private:
	void OnSetActive(bool abActive) override;
	void OnTransformUpdate(iEntity3D* apEntity) override;
	void OnConnectionStateChange(iLuxEntity*, int) override {}
	void SetFlowActive(bool abActive);

	tString msFlowBehavior;
	float mfInitialVelocity = 0;
	bool mbReady = false;
	bool mbRegistered = false;
};

class cLuxAreaLoader_Flex : public iLuxAreaLoader
{
public:
	explicit cLuxAreaLoader_Flex(const tString& asName) : iLuxAreaLoader(asName) {}

	iLuxArea* CreateArea(const tString& asName, int alID, cLuxMap* apMap) override;
	void LoadVariables(iLuxArea* apArea, cWorld* apWorld) override;
	void SetupArea(iLuxArea*, cWorld*) override {}
};
