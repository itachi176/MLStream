/*
 * Compiled Core ML models, kept from one run to the next. Core ML prepares a
 * model for the chip when it is loaded and remembers that for the place the
 * compiled model is at: one that is compiled to a new temporary folder each
 * time is prepared each time, and what Core ML remembers piles up.
 *
 * ~/Library/Caches/mlstream/models (MLSTREAM_CACHE_DIR/models), one
 * NAME-PATH-STATE.mlmodelc for each model file: PATH stands for where it is,
 * STATE for its size, its dates and the version of macOS. Models that changed
 * or were not used for a month are deleted when another one is added.
 */
#ifndef __ML_COREML_CACHE_H__
#define __ML_COREML_CACHE_H__

#import <Foundation/Foundation.h>

/* Where the compiled model is; compiles it if it is not there yet. With
 * `again` an entry that is there is made new: it could not be loaded.
 * *temporary: no folder to keep it in, the caller deletes it. */
NSURL *ml_coreml_cache_get (NSURL *model, BOOL again, BOOL *temporary,
    NSError **error);

#endif /* __ML_COREML_CACHE_H__ */
