#ifndef FOXHOLLOW_AUDIT_H_
#define FOXHOLLOW_AUDIT_H_

#ifdef __cplusplus
extern "C" {
#endif

typedef enum FhAuditKind {
  FH_AUDIT_SHADOW,
  FH_AUDIT_AMBIENT,
  FH_AUDIT_LIGHTS,
  FH_AUDIT_OPEN,
  FH_AUDIT_CLOSED,
  FH_AUDIT_PRIMARY,
  FH_AUDIT_MIRROR,
  FH_AUDIT_WATER,
  FH_AUDIT_KIND_COUNT,
  FH_AUDIT_NONE = -1
} FhAuditKind;

int fhAuditFindKind(const char* name);
int fhAuditStart(FhAuditKind kind, const char* spot, const char* mode, const float* area, const char* output);
int fhAuditActive(void);
int fhAuditUpdate(void);
int fhAuditFailures(void);
int fhAuditShading(void);
int fhAuditAllObjects(void);
void fhAuditBeginScene(void);
void fhAuditEndScene(void);

#ifdef __cplusplus
}
#endif

#endif
