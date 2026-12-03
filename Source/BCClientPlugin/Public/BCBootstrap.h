#pragma once

#include "CoreMinimal.h"

// Called from the BrainCloudTuning.cpp that Tools > brainCloud writes into the game module.
BCCLIENTPLUGIN_API void BrainCloud_Bootstrap(void (*Fill)(unsigned char* Out, unsigned long Length));
