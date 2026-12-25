/*
 * Copyright © 2009-2020 Frictional Games
 * 
 * This file is part of Amnesia: The Dark Descent.
 * 
 * Amnesia: The Dark Descent is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation, either version 3 of the License, or
 * (at your option) any later version. 

 * Amnesia: The Dark Descent is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 * 
 * You should have received a copy of the GNU General Public License
 * along with Amnesia: The Dark Descent.  If not, see <https://www.gnu.org/licenses/>.
 */

#ifndef HPL_LOGICTIMER_H
#define HPL_LOGICTIMER_H


namespace hpl {

	class iLowLevelSystem;

	class cLogicTimer
	{
	public:
		// Tests can substitute a monotonic millisecond clock.
		cLogicTimer(int alUpdatesPerSec,iLowLevelSystem *apLowLevelSystem, double (*apClock)() = 0);
		~cLogicTimer();

		/**
		 * Discard elapsed time after a pause or load.
		 */
		void Reset();
		/**
		 * Sample elapsed time on the first call and consume one fixed step if due.
		 */
		bool WantUpdate();

		/**
		 * Finish the batch and discard excess whole steps if the limit was reached.
		 */
		void EndUpdateLoop();

		/**
		 * Set the number of times per second to update
		 * \param alUpdatesPerSec 
		 */
		void SetUpdatesPerSec(int alUpdatesPerSec);

		/**
		 * Sets the maximum updates in a row.
		 * \param alUpdatesPerSec 
		 */
		void SetMaxUpdates(int alMax);

		/**
		 * Get the number of updates per second.
		 */
		int GetUpdatesPerSec();
		/**
		 * Get the size of each step in seconds.
		 */
		float GetStepSize();

		double GetLocalTime(){ return mlLocalTime;}
		double GetLocalTimeAdd(){ return mlLocalTimeAdd;}

		void SetSpeedMul(float afX);
		
	private:
		void AccumulateTime();
		static double GetMonotonicTime();

		double mlLocalTime;
		double mlLocalTimeAdd;

		double mfSpeedMul;
		double mfAccumulator;
		double mfLastTime;
		bool mbInUpdateLoop;
		double (*mpClock)();

		int mlMaxUpdates;
		int mlUpdateCount;

		iLowLevelSystem *mpLowLevelSystem;
	};

};
#endif // HPL_LOGICTIMER_H
