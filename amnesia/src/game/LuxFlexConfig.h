// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include "LuxBase.h"
#include <limits>

namespace LuxFlexConfig
{
	// Stage defaults for missing attributes. The caller controls when the file is saved.
	cFlexSettings Load(cConfigFile* mainConfig);
	void Store(cConfigFile* mainConfig, const cFlexSettings& settings);

	bool ParseCount(const tString& text, int& value, int maximum);
	bool ParseFloat(const tString& text, float& value, float maximum = (std::numeric_limits<float>::max)(), float minimum = 0.0f);
	tString FormatFloat(float value);
}
