/*
 * Core ML backend (MLInferBackend subclass "coreml"): MLModel +
 * predictionsFromBatch, outputs exposed as MLTensor views (no copies) while
 * the caller's callback runs.
 *
 * Outputs: multi-arrays are given as they are. Classifier models (Create
 * ML, Ultralytics -cls, coremltools ClassifierConfig) output a
 * class -> probability dictionary instead (plus the top label as a string):
 * the dictionary becomes a float32 [C] tensor in the order of the model's
 * class labels, which are also the backend's labels; string outputs are
 * skipped.
 *
 * mlinfer predicts on several threads at once, but an MLModel may only be
 * used by one thread at a time (Apple's MLModel documentation): each thread
 * takes one of up to MAX_INSTANCES instances of the model for a prediction.
 *
 * Models that are not compiled (.mlpackage, .mlmodel) are compiled once
 * (coremlcache.h).
 *
 * [model] keys read here: compute-units = all | ane | gpu | cpu.
 */
#import <CoreML/CoreML.h>
#import <Foundation/Foundation.h>

#include "coreml.h"
#include "coremlcache.h"
#include "mlconfig-private.h"

#include <gst/gst.h>

GST_DEBUG_CATEGORY_STATIC (ml_coreml_debug);
#define GST_CAT_DEFAULT ml_coreml_debug

typedef struct {
  gchar *name;
  gboolean is_dict;             /* class -> probability dictionary */
} Output;

/* As fast as one instance shared by all threads for every model measured
 * (YOLO, DEIM, RT-DETR, classifiers, OCR), on the Neural Engine and the GPU.
 * More were not faster, with 2 or 3 some models are slower. */
#define MAX_INSTANCES 4

typedef struct {
  MLInferBackend parent;
  /* model instances (lock) */
  GMutex lock;
  GCond cond;                   /* one is idle again */
  GPtrArray *idle;              /* MLModel *, +1 */
  guint n_instances;            /* idle, in use or being loaded */
  guint max_instances;          /* fewer when the last did not load */

  void *model_url;              /* NSURL * all are loaded from, +1 */
  gboolean compiled_here;       /* it is a temporary .mlmodelc of ours */
  MLComputeUnits units;
  void *class_index;            /* NSDictionary label -> NSNumber index, +1 */
  gchar *input_name;
  guint width, height;
  OSType format;
  GArray *outputs;              /* Output, model output order (sorted) */
  gchar **labels;
} MLCoreMLBackend;

typedef struct {
  MLInferBackendClass parent_class;
} MLCoreMLBackendClass;

G_DEFINE_TYPE (MLCoreMLBackend, ml_coreml_backend, ML_TYPE_INFER_BACKEND);

static void
set_error (GError **error, const gchar *what, NSError *e)
{
  g_set_error (error, GST_RESOURCE_ERROR, GST_RESOURCE_ERROR_FAILED, "%s: %s",
      what, e ? e.localizedDescription.UTF8String : "unknown error");
}

static gboolean
compute_units_from_string (const gchar *s, MLComputeUnits *out)
{
  if (!s || g_str_equal (s, "all"))
    *out = MLComputeUnitsAll;
  else if (g_str_equal (s, "cpu"))
    *out = MLComputeUnitsCPUOnly;
  else if (g_str_equal (s, "gpu"))
    *out = MLComputeUnitsCPUAndGPU;
  else if (g_str_equal (s, "ane"))
    *out = MLComputeUnitsCPUAndNeuralEngine;
  else
    return FALSE;
  return TRUE;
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

/* Classifier models: labels in classLabels order, and label -> index for
 * turning the probability dictionary into a tensor. */
static gchar **
labels_from_classifier (MLModel *model, NSDictionary **index)
{
  NSArray *cls = model.modelDescription.classLabels;
  NSMutableDictionary *idx;
  GPtrArray *out;

  if (cls.count == 0)
    return NULL;
  idx = [NSMutableDictionary dictionaryWithCapacity:cls.count];
  out = g_ptr_array_new ();
  for (NSUInteger i = 0; i < cls.count; i++) {
    idx[cls[i]] = @(i);
    g_ptr_array_add (out, g_strdup ([cls[i] description].UTF8String));
  }
  g_ptr_array_add (out, NULL);
  *index = idx;
  return (gchar **) g_ptr_array_free (out, FALSE);
}

static MLModel *
load_instance (MLCoreMLBackend *b, NSError **e)
{
  MLModelConfiguration *cfg = [MLModelConfiguration new];

  cfg.computeUnits = b->units;
  return [MLModel modelWithContentsOfURL:(__bridge NSURL *) b->model_url
                           configuration:cfg
                                   error:e];
}

static void
forget_url (MLCoreMLBackend *b)
{
  NSURL *u = b->model_url ? CFBridgingRelease (b->model_url) : nil;

  b->model_url = NULL;
  if (u && b->compiled_here)
    [[NSFileManager defaultManager] removeItemAtURL:u error:nil];
  b->compiled_here = FALSE;
}

/* An instance for this thread alone, until release_instance (). Others are
 * loaded (10 to 40 ms each) when the first ones are busy: with one stream
 * there is never more than one. */
static MLModel *
acquire_instance (MLCoreMLBackend *b)
{
  MLModel *model = nil;

  g_mutex_lock (&b->lock);
  while (!model) {
    if (b->idle->len > 0) {
      /* the last one used, so the others stay unused if they can */
      model = CFBridgingRelease (g_ptr_array_steal_index (b->idle,
              b->idle->len - 1));
    } else if (b->n_instances < b->max_instances) {
      NSError *e = nil;

      b->n_instances++;
      g_mutex_unlock (&b->lock);
      model = load_instance (b, &e);
      g_mutex_lock (&b->lock);
      if (model) {
        GST_INFO ("instance %u of the model", b->n_instances);
      } else {
        /* out of memory? The first one always exists: share those we have */
        b->n_instances--;
        b->max_instances = b->n_instances;
        GST_WARNING ("no further instance of the model, going on with %u: %s",
            b->n_instances, e.localizedDescription.UTF8String);
      }
    } else {
      g_cond_wait (&b->cond, &b->lock);
    }
  }
  g_mutex_unlock (&b->lock);
  return model;
}

static void
release_instance (MLCoreMLBackend *b, MLModel *model)
{
  g_mutex_lock (&b->lock);
  g_ptr_array_add (b->idle, (void *) CFBridgingRetain (model));
  g_cond_signal (&b->cond);
  g_mutex_unlock (&b->lock);
}

static gboolean
coreml_load (MLInferBackend *backend, const gchar *model_path, GKeyFile *kf,
    GError **error)
{
  MLCoreMLBackend *b = (MLCoreMLBackend *) backend;
  gchar *units = cfg_string (kf, "model", "compute-units", NULL);

  if (!compute_units_from_string (units, &b->units)) {
    GError *err = NULL;
    cfg_bad_value ("model", "compute-units", units, "all, ane, gpu or cpu",
        &err);
    g_propagate_error (error, err);
    g_free (units);
    return FALSE;
  }

  @autoreleasepool {
    NSURL *file = [NSURL fileURLWithPath:@(model_path)];
    BOOL compiled = [file.pathExtension isEqualToString:@"mlmodelc"];
    NSError *e = nil;
    NSDictionary *index = nil;
    MLModel *model = nil;
    gint64 t0 = g_get_monotonic_time ();

    /* twice: what was kept may be damaged */
    for (guint i = 0; !model && i < (compiled ? 1 : 2); i++) {
      BOOL temporary = NO;
      NSURL *url = compiled ? file : ml_coreml_cache_get (file, i > 0,
          &temporary, &e);

      if (!url) {
        set_error (error, "compile model", e);
        g_free (units);
        return FALSE;
      }
      forget_url (b);
      b->compiled_here = temporary;
      b->model_url = (void *) CFBridgingRetain (url);
      model = load_instance (b, &e);
    }
    GST_INFO ("loaded %s in %.2f s", model_path,
        (g_get_monotonic_time () - t0) / 1e6);
    if (!model) {
      set_error (error, "load model", e);
      g_free (units);
      return FALSE;
    }
    b->n_instances = 1;
    release_instance (b, model);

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
      g_free (units);
      return FALSE;
    }

    b->labels = labels_from_classifier (model, &index);
    if (b->labels)
      b->class_index = (void *) CFBridgingRetain (index);
    else
      b->labels = labels_from_metadata (model);

    NSDictionary *outs = model.modelDescription.outputDescriptionsByName;
    for (NSString *name in [outs.allKeys
            sortedArrayUsingSelector:@selector (compare:)]) {
      MLFeatureDescription *fd = outs[name];
      MLFeatureType t = fd.type;
      Output o = { NULL, t == MLFeatureTypeDictionary };
      if (t != MLFeatureTypeMultiArray &&
          !(o.is_dict && b->class_index))
        continue;               /* e.g. the classifier's top label string */
      o.name = g_strdup (name.UTF8String);
      g_array_append_val (b->outputs, o);
    }
    if (b->outputs->len == 0) {
      g_set_error (error, GST_RESOURCE_ERROR, GST_RESOURCE_ERROR_SETTINGS,
          "%s: no multi-array or class probability output", model_path);
      g_free (units);
      return FALSE;
    }

    GST_INFO ("model %s: input '%s' %ux%u, %u output(s), %u labels, "
        "compute-units=%s%s", model_path, b->input_name, b->width, b->height,
        b->outputs->len, b->labels ? g_strv_length (b->labels) : 0,
        units ? units : "all", b->class_index ? ", classifier" : "");
  }
  g_free (units);
  return TRUE;
}

static void
coreml_get_input_info (MLInferBackend *backend, MLInferInputInfo *info)
{
  MLCoreMLBackend *b = (MLCoreMLBackend *) backend;

  info->width = b->width;
  info->height = b->height;
  info->pixel_format = b->format;
}

static const gchar *const *
coreml_get_labels (MLInferBackend *backend)
{
  return (const gchar * const *) ((MLCoreMLBackend *) backend)->labels;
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

/* Keep every multi-array's bytes valid at once by nesting
 * getBytesWithHandler; dictionary outputs are already in `tensors`. */
static void
with_tensors (NSArray *values, GArray *outputs, NSUInteger i,
    MLTensor *tensors, BOOL *ok, void (^body) (void))
{
  if (i == values.count) {
    body ();
    return;
  }
  if (g_array_index (outputs, Output, i).is_dict) {
    with_tensors (values, outputs, i + 1, tensors, ok, body);
    return;
  }
  MLMultiArray *a = values[i];
  [a getBytesWithHandler:^(const void *bytes, NSInteger size) {
    (void) size;
    if (!fill_tensor (a, bytes, g_array_index (outputs, Output, i).name,
            &tensors[i])) {
      *ok = NO;
      return;
    }
    with_tensors (values, outputs, i + 1, tensors, ok, body);
  }];
}

static gboolean
coreml_predict (MLInferBackend *backend, const CVPixelBufferRef *inputs,
    guint n, MLInferOutputFunc func, gpointer user_data, GError **error)
{
  MLCoreMLBackend *b = (MLCoreMLBackend *) backend;
  NSDictionary *class_index = (__bridge NSDictionary *) b->class_index;
  guint n_cls = b->labels ? g_strv_length (b->labels) : 0;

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
    MLModel *model = acquire_instance (b);
    id<MLBatchProvider> results = [model predictionsFromBatch:batch error:&e];
    release_instance (b, model);        /* the results are ours */
    if (!results) {
      set_error (error, "prediction", e);
      return FALSE;
    }

    guint n_out = b->outputs->len;
    MLTensor *tensors = g_newa (MLTensor, n_out);
    gfloat *probs = n_cls ? g_new (gfloat, n_cls) : NULL;

    for (NSInteger i = 0; i < results.count; i++) {
      id<MLFeatureProvider> fp = [results featuresAtIndex:i];
      NSMutableArray *values = [NSMutableArray arrayWithCapacity:n_out];

      for (guint k = 0; k < n_out; k++) {
        const Output *o = &g_array_index (b->outputs, Output, k);
        MLFeatureValue *fv = [fp featureValueForName:@(o->name)];

        if (o->is_dict) {
          MLTensor *t = &tensors[k];
          memset (probs, 0, n_cls * sizeof (gfloat));
          [fv.dictionaryValue enumerateKeysAndObjectsUsingBlock:^(id key,
                  NSNumber *val, BOOL *stop) {
            (void) stop;
            NSNumber *idx = class_index[key];
            if (idx && idx.unsignedIntValue < n_cls)
              probs[idx.unsignedIntValue] = val.floatValue;
          }];
          memset (t, 0, sizeof (*t));
          t->name = o->name;
          t->dtype = ML_TENSOR_FLOAT32;
          t->ndims = 1;
          t->shape[0] = n_cls;
          t->strides[0] = 1;
          t->data = probs;
          [values addObject:[NSNull null]];
          continue;
        }
        if (!fv.multiArrayValue) {
          g_set_error (error, GST_RESOURCE_ERROR, GST_RESOURCE_ERROR_SETTINGS,
              "output '%s' is not a multi-array", o->name);
          g_free (probs);
          return FALSE;
        }
        [values addObject:fv.multiArrayValue];
      }

      __block BOOL ok = YES;
      with_tensors (values, b->outputs, 0, tensors, &ok, ^{
        func ((guint) i, tensors, n_out, user_data);
      });
      if (!ok) {
        g_set_error (error, GST_RESOURCE_ERROR, GST_RESOURCE_ERROR_SETTINGS,
            "unsupported output data type");
        g_free (probs);
        return FALSE;
      }
    }
    g_free (probs);
    return TRUE;
  }
}

static void
coreml_finalize (GObject *obj)
{
  MLCoreMLBackend *b = (MLCoreMLBackend *) obj;

  for (guint i = 0; i < b->idle->len; i++)
    CFBridgingRelease (b->idle->pdata[i]);
  g_ptr_array_unref (b->idle);
  g_mutex_clear (&b->lock);
  g_cond_clear (&b->cond);
  if (b->class_index)
    CFBridgingRelease (b->class_index);
  forget_url (b);
  g_free (b->input_name);
  for (guint i = 0; i < b->outputs->len; i++)
    g_free (g_array_index (b->outputs, Output, i).name);
  g_array_unref (b->outputs);
  g_strfreev (b->labels);
  G_OBJECT_CLASS (ml_coreml_backend_parent_class)->finalize (obj);
}

static void
ml_coreml_backend_class_init (MLCoreMLBackendClass *klass)
{
  MLInferBackendClass *bc = (MLInferBackendClass *) klass;

  G_OBJECT_CLASS (klass)->finalize = coreml_finalize;
  bc->load = coreml_load;
  bc->get_input_info = coreml_get_input_info;
  bc->get_labels = coreml_get_labels;
  bc->predict = coreml_predict;
  GST_DEBUG_CATEGORY_INIT (ml_coreml_debug, "mlcoreml", 0,
      "MLStream Core ML backend");
}

static void
ml_coreml_backend_init (MLCoreMLBackend *b)
{
  b->outputs = g_array_new (FALSE, FALSE, sizeof (Output));
  g_mutex_init (&b->lock);
  g_cond_init (&b->cond);
  b->idle = g_ptr_array_new ();
  b->max_instances = MAX_INSTANCES;
}

void
ml_coreml_backend_register (void)
{
  ml_infer_backend_register ("coreml", ml_coreml_backend_get_type ());
}
