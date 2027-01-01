#ifndef FOXHOLLOW_TEST_H_
#define FOXHOLLOW_TEST_H_

#ifdef __cplusplus
extern "C" {
#endif

typedef enum FhCaptureStatus {
  FH_CAPTURE_BUSY = 0,
  FH_CAPTURE_DONE,
  FH_CAPTURE_FAILED
} FhCaptureStatus;

int fhTestActive(void);
int fhTestValidateEnvironment(void);
int fhTestLoadSave(void);
int fhTestSteady(void);
void fhTestUpdate(void);
void fhTestApplyCamera(void);
void fhTestApplyPad(signed char* x, signed char* y, unsigned short* buttons);

int fhCaptureRequest(const char* path);
FhCaptureStatus fhCapturePoll(void);
void fhCaptureFrame(void);

#ifdef __cplusplus
}
#endif

#endif
