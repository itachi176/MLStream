/*
 * Core ML backend: MLModel + predictionsFromBatch, outputs exposed as
 * MLTensor views (no copies) while the caller's callback runs.
 */
#import <CoreML/CoreML.h>
#import <Foundation/Foundation.h>

#include "mlinferbackend.h"

#include <gst/gst.h>

GST_DEBUG_CATEGORY_STATIC (ml_coreml_debug);
#define GST_CAT_DEFAULT ml_coreml_debug

struct _MLInferBackend {
  void *model;                  /* MLModel *, +1 */
  void *compiled_url;           /* NSURL * of a temp .mlmodelc we own, or NULL */
  gchar *input_name;
  guint width, height;
  OSType format;
  GPtrArray *output_names;      /* gchar*, model output order (sorted) */
  gchar **labels;
};

#define MODEL(b) ((__bridge MLModel *) (b)->model)

static void
set_error (GError **error, const gchar *what, NSError *e)
{
  g_set_error (error, GST_RESOURCE_ERROR, GST_RESOURCE_ERROR_FAILED, "%s: %s", what,
      e ? e.localizedDescription.UTF8String : "unknown error");
}

static MLComputeUnits
compute_units_from_string (const gchar *s)
{
  if (g_strcmp0 (s, "cpu") == 0)
    return MLComputeUnitsCPUOnly;
  if (g_strcmp0 (s, "gpu") == 0)
    return MLComputeUnitsCPUAndGPU;
  if (g_strcmp0 (s, "ane") == 0)
    return MLComputeUnitsCPUAndNeuralEngine;
  return MLComputeUnitsAll;
}

/* Ultralytics stores names as "{0: 'person', 1: 'bicycle', ...}". */
static gchar **
labels_from_metadata (MLModel *model)
{
  NSDictionary *user = model.modelDescription.metadata[MLModelCreatorDefinedKey];
  NSString *names = user[@"names"];
  NSRegularExpression *re;
  GPtrArray *out;

  if (![names isKindOfClass:[NSString class]])
    return NULL;
  re = [NSRegularExpression
      regularExpressionWithPattern:@"(\\d+)\\s*:\\s*'([^']*)'"
                           options:0
                             error:nil];
  out = g_ptr_array_new ();
  for (NSTextCheckingResult *m in [re matchesInString:names options:0
                                      range:NSMakeRange (0, names.length)]) {
    NSUInteger idx = (NSUInteger) [[names substringWithRange:[m rangeAtIndex:1]]
        integerValue];
    while (out->len <= idx)
      g_ptr_array_add (out, g_strdup (""));
    g_free (out->pdata[idx]);
    out->pdata[idx] =
        g_strdup ([names substringWithRange:[m rangeAtIndex:2]].UTF8String);
  }
  if (out->len == 0) {
    g_ptr_array_free (out, TRUE);
    return NULL;
  }
  g_ptr_array_add (out, NULL);
  return (gchar **) g_ptr_array_free (out, FALSE);
}

MLInferBackend *
ml_coreml_backend_new (const gchar *model_path, const gchar *compute_units,
    GError **error)
{
  static gsize init = 0;
  if (g_once_init_enter (&init)) {
    GST_DEBUG_CATEGORY_INIT (ml_coreml_debug, "mlcoreml", 0,
        "MLStream Core ML backend");
    g_once_init_leave (&init, 1);
  }

  @autoreleasepool {
    NSURL *url = [NSURL fileURLWithPath:@(model_path)];
    NSURL *compiled = nil, *load_url = url;
    NSError *e = nil;

    if (![url.pathExtension isEqualToString:@"mlmodelc"]) {
      gint64 t0 = g_get_monotonic_time ();
      compiled = [MLModel compileModelAtURL:url error:&e];
      if (!compiled) {
        set_error (error, "compile model", e);
        return NULL;
      }
      GST_INFO ("compiled %s in %.2f s", model_path,
          (g_get_monotonic_time () - t0) / 1e6);
      load_url = compiled;
    }

    MLModelConfiguration *cfg = [MLModelConfiguration new];
    cfg.computeUnits = compute_units_from_string (compute_units);
    MLModel *model = [MLModel modelWithContentsOfURL:load_url
                                       configuration:cfg
                                               error:&e];
    if (!model) {
      set_error (error, "load model", e);
      if (compiled)
        [[NSFileManager defaultManager] removeItemAtURL:compiled error:nil];
      return NULL;
    }

    MLInferBackend *b = g_new0 (MLInferBackend, 1);
    b->model = (void *) CFBridgingRetain (model);
    b->compiled_url = compiled ? (void *) CFBridgingRetain (compiled) : NULL;
    b->output_names = g_ptr_array_new_with_free_func (g_free);

    for (NSString *name in model.modelDescription.inputDescriptionsByName) {
      MLFeatureDescription *d =
          model.modelDescription.inputDescriptionsByName[name];
      if (d.type == MLFeatureTypeImage) {
        b->input_name = g_strdup (name.UTF8String);
        b->width = (guint) d.imageConstraint.pixelsWide;
        b->height = (guint) d.imageConstraint.pixelsHigh;
        b->format = d.imageConstraint.pixelFormatType;
        break;
      }
    }
    if (!b->input_name) {
      g_set_error (error, GST_RESOURCE_ERROR, GST_RESOURCE_ERROR_SETTINGS,
          "%s: no image input (multi-array inputs not supported yet)",
          model_path);
      ml_infer_backend_free (b);
      return NULL;
    }

    NSArray *outs = [model.modelDescription.outputDescriptionsByName.allKeys
        sortedArrayUsingSelector:@selector (compare:)];
    for (NSString *name in outs)
      g_ptr_array_add (b->output_names, g_strdup (name.UTF8String));

    b->labels = labels_from_metadata (model);

    GST_INFO ("model %s: input '%s' %ux%u, %u output(s), %u labels, "
        "compute-units=%s", model_path, b->input_name, b->width, b->height,
        b->output_names->len, b->labels ? g_strv_length (b->labels) : 0,
        compute_units);
    return b;
  }
}

void
ml_infer_backend_free (MLInferBackend *b)
{
  if (!b)
    return;
  if (b->model)
    CFBridgingRelease (b->model);
  if (b->compiled_url) {
    NSURL *u = CFBridgingRelease (b->compiled_url);
    [[NSFileManager defaultManager] removeItemAtURL:u error:nil];
  }
  g_free (b->input_name);
  if (b->output_names)
    g_ptr_array_free (b->output_names, TRUE);
  g_strfreev (b->labels);
  g_free (b);
}

guint
ml_infer_backend_input_width (MLInferBackend *b)
{
  return b->width;
}

guint
ml_infer_backend_input_height (MLInferBackend *b)
{
  return b->height;
}

OSType
ml_infer_backend_input_format (MLInferBackend *b)
{
  return b->format;
}

const gchar *const *
ml_infer_backend_labels (MLInferBackend *b)
{
  return (const gchar * const *) b->labels;
}

static gboolean
fill_tensor (MLMultiArray *a, const void *bytes, const gchar *name,
    MLTensor *t)
{
  memset (t, 0, sizeof (*t));
  t->name = name;
  t->data = bytes;
  switch (a.dataType) {
    case MLMultiArrayDataTypeFloat32:
      t->dtype = ML_TENSOR_FLOAT32;
      break;
    case MLMultiArrayDataTypeFloat16:
      t->dtype = ML_TENSOR_FLOAT16;
      break;
    case MLMultiArrayDataTypeDouble:
      t->dtype = ML_TENSOR_FLOAT64;
      break;
    case MLMultiArrayDataTypeInt32:
      t->dtype = ML_TENSOR_INT32;
      break;
    default:
      return FALSE;
  }
  t->ndims = (guint) MIN (a.shape.count, ML_TENSOR_MAX_DIMS);
  for (guint d = 0; d < t->ndims; d++) {
    t->shape[d] = a.shape[d].longLongValue;
    t->strides[d] = a.strides[d].longLongValue;
  }
  return TRUE;
}

/* Keep every output's bytes valid at once by nesting getBytesWithHandler. */
static void
with_tensors (NSArray<MLMultiArray *> *arrays, GPtrArray *names, NSUInteger i,
    MLTensor *tensors, BOOL *ok, void (^body) (void))
{
  if (i == arrays.count) {
    body ();
    return;
  }
  [arrays[i] getBytesWithHandler:^(const void *bytes, NSInteger size) {
    (void) size;
    if (!fill_tensor (arrays[i], bytes, names->pdata[i], &tensors[i])) {
      *ok = NO;
      return;
    }
    with_tensors (arrays, names, i + 1, tensors, ok, body);
  }];
}

gboolean
ml_infer_backend_predict (MLInferBackend *b, const CVPixelBufferRef *inputs,
    guint n, MLInferOutputFunc func, gpointer user_data, GError **error)
{
  @autoreleasepool {
    NSMutableArray *providers = [NSMutableArray arrayWithCapacity:n];
    NSString *input = @(b->input_name);
    NSError *e = nil;

    for (guint i = 0; i < n; i++) {
      MLFeatureValue *v = [MLFeatureValue featureValueWithPixelBuffer:inputs[i]];
      MLDictionaryFeatureProvider *p = [[MLDictionaryFeatureProvider alloc]
          initWithDictionary:@{input: v} error:&e];
      if (!p) {
        set_error (error, "feature provider", e);
        return FALSE;
      }
      [providers addObject:p];
    }

    MLArrayBatchProvider *batch =
        [[MLArrayBatchProvider alloc] initWithFeatureProviderArray:providers];
    id<MLBatchProvider> results = [MODEL (b) predictionsFromBatch:batch
                                                            error:&e];
    if (!results) {
      set_error (error, "prediction", e);
      return FALSE;
    }

    guint n_out = b->output_names->len;
    MLTensor *tensors = g_newa (MLTensor, n_out);

    for (NSInteger i = 0; i < results.count; i++) {
      id<MLFeatureProvider> fp = [results featuresAtIndex:i];
      NSMutableArray<MLMultiArray *> *arrays = [NSMutableArray array];

      for (guint k = 0; k < n_out; k++) {
        MLMultiArray *a = [fp featureValueForName:@(
                (const char *) b->output_names->pdata[k])].multiArrayValue;
        if (!a) {
          g_set_error (error, GST_RESOURCE_ERROR, GST_RESOURCE_ERROR_SETTINGS,
              "output '%s' is not a multi-array",
              (const char *) b->output_names->pdata[k]);
          return FALSE;
        }
        [arrays addObject:a];
      }

      __block BOOL ok = YES;
      with_tensors (arrays, b->output_names, 0, tensors, &ok, ^{
        func ((guint) i, tensors, n_out, user_data);
      });
      if (!ok) {
        g_set_error (error, GST_RESOURCE_ERROR, GST_RESOURCE_ERROR_SETTINGS,
            "unsupported output data type");
        return FALSE;
      }
    }
    return TRUE;
  }
}
