// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include "math/MathTypes.h"
#include <memory>

namespace hpl {

	class iPhysicsBody;
	class iPhysicsWorld;

	// No SDK types or runtime dependencies in the public physics interface.
	class iFlexWorld
	{
	public:
		static constexpr int MaxParticles = 16000;
		static std::unique_ptr<iFlexWorld> Create();
		virtual ~iFlexWorld() = default;
		virtual bool Emit(const cVector3f& avCenter, const cVector3f& avVelocity, int alSide) = 0;
		virtual bool Update(iPhysicsWorld& aWorld, float afTimeStep) = 0;
		virtual void ForgetBody(iPhysicsBody* apBody) = 0;
		virtual const std::vector<cVector3f>& GetParticles() = 0;
	};
}
