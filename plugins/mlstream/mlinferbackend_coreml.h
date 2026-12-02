/*
 * Core ML backend ("coreml"), see mlinferbackend_coreml.m.
 */
#ifndef __ML_INFER_BACKEND_COREML_H__
#define __ML_INFER_BACKEND_COREML_H__

#include <mlstream/mlinferbackend.h>

G_BEGIN_DECLS

/* Registers "coreml" with ml_infer_backend_register(). */
void ml_coreml_backend_register (void);

G_END_DECLS

#endif /* __ML_INFER_BACKEND_COREML_H__ */
