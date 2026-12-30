/*
 * Core ML backend ("coreml"), see coreml.m. One backend = one file in
 * backends/, registered in plugin_init().
 */
#ifndef __ML_BACKEND_COREML_H__
#define __ML_BACKEND_COREML_H__

#include <mlstream/mlinferbackend.h>

G_BEGIN_DECLS

/* Registers "coreml" with ml_infer_backend_register(). */
void ml_coreml_backend_register (void);

G_END_DECLS

#endif /* __ML_BACKEND_COREML_H__ */
