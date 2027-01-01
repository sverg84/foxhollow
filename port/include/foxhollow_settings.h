#ifndef FOXHOLLOW_SETTINGS_H_
#define FOXHOLLOW_SETTINGS_H_

#include <dolphin/types.h>

#ifdef __cplusplus
extern "C" {
#endif

void fhSettingsRead(f32* stored);
int fhSettingsWrite(void);

void fhSettingsInit(void);
void fhSettingsShutdown(void);
void fhSettingsDraw(void);
void fhSettingsUpdate(void);
void fhSettingsOpen(int open);

#ifdef __cplusplus
}
#endif

#endif
