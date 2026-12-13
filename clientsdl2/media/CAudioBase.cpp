/*
 * CAudioBase.cpp, part of VCMI engine
 *
 * Authors: listed in file AUTHORS in main folder
 *
 * License: GNU General Public License v2.0 or later
 * Full text of license available in license.txt file, in main folder
 *
 */
#include "StdInc.h"
#include "CAudioBase.h"

#include <SDL_mixer.h>

int CAudioBase::initializationCounter = 0;
bool CAudioBase::initializeSuccess = false;

CAudioBase::CAudioBase()
{
	// Kindle port: VCMI_NO_AUDIO (nothing to hear: no headphones, or both
	// volumes at 0): audio isn't opened at all, as if it had failed, so
	// sound and music are skipped altogether (no decoding, no CPU).
#ifdef VCMI_EINK
	if(initializationCounter == 0 && getenv("VCMI_NO_AUDIO"))
		logGlobal->info("Audio off (VCMI_NO_AUDIO)");
	else
#endif
	if(initializationCounter == 0)
	{
		if(Mix_OpenAudio(44100, MIX_DEFAULT_FORMAT, 2, 1024) == -1)
			logGlobal->error("Mix_OpenAudio error: %s", Mix_GetError());
		else
			initializeSuccess = true;
	}
	++initializationCounter;
}

bool CAudioBase::isInitialized() const
{
	return initializeSuccess;
}

CAudioBase::~CAudioBase()
{
	--initializationCounter;

	if(initializationCounter == 0 && initializeSuccess)
	{
		Mix_CloseAudio();
		initializeSuccess = false;
	}
}
