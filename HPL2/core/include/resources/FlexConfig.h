// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include "physics/PhysicsTypes.h"
#include <limits>

namespace hpl { class cConfigFile; class cXmlElement; namespace FlexConfig
{
	// Stage defaults for missing attributes. The caller controls when the file is saved.
	cFlexSettings Load(cConfigFile* mainConfig);
	// An explicit Apply changes only FleX preferences in the latest file.
	cFlexSettings ReadLatest(cConfigFile* mainConfig);
	bool Save(cConfigFile* mainConfig, const cFlexSettings& settings);
	// Ordinary game saves preserve FleX preferences already on disk.
	bool SaveMain(cConfigFile* mainConfig);

	// Overlay valid map attributes on the caller's defaults. An empty or
	// unrecognized block behaves like a map with no authored settings.
	bool LoadMap(cXmlElement* mapData, cFlexSettings& settings);
	void SaveMap(cXmlElement* mapData, const cFlexSettings& settings);

	bool ParseCount(const tString& text, int& value, int maximum, int minimum = 1);
	bool ParseFloat(const tString& text, float& value, float maximum = (std::numeric_limits<float>::max)(), float minimum = 0.0f);
	tString FormatFloat(float value);
}
}
