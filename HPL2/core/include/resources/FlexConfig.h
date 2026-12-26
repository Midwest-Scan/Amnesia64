// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include "physics/PhysicsTypes.h"
#include <limits>

namespace hpl { class cConfigFile; namespace FlexConfig
{
	// Stage defaults for missing attributes. The caller controls when the file is saved.
	cFlexSettings Load(cConfigFile* mainConfig);
	// An explicit Apply changes only FleX preferences in the latest file.
	cFlexSettings ReadLatest(cConfigFile* mainConfig);
	bool Save(cConfigFile* mainConfig, const cFlexSettings& settings);
	// Ordinary game saves preserve FleX preferences written by the editor.
	bool SaveMain(cConfigFile* mainConfig);

	bool ParseCount(const tString& text, int& value, int maximum);
	bool ParseFloat(const tString& text, float& value, float maximum = (std::numeric_limits<float>::max)(), float minimum = 0.0f);
	tString FormatFloat(float value);
}
}
