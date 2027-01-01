#include "foxhollow_config.h"

#include <dolphin/gx/GXAurora.h>
#include <dolphin/types.h>

#include "main/dll/dll_0015_save_settings.h"
#include "main/dll/savedata_struct.h"

int setWidescreen(u8 enabled);

void fhSettingsApplyScreenStyle(void) {
  AuroraSetDisplayAspect(fhConfigDisplayAspect());
  setWidescreen(getSaveFileStruct()->widescreenEnabled);
}
