/*
 * How many frames a decoder must hold back to output in presentation order,
 * read from the stream's own SPS (avcC / hvcC codec_data).
 *
 * Needed when buffers carry no DTS (RTP/RTSP): mldec then cannot use its
 * "PTS <= last DTS" rule and holds `depth` decoded frames instead.
 */
#define GST_USE_UNSTABLE_API     /* codecparsers */
#include "mlreorder.h"

#include <gst/codecparsers/gsth264parser.h>
#include <gst/codecparsers/gsth265parser.h>

/* H.264 Table A-1: MaxDpbMbs per level_idc. */
static guint
h264_max_dpb_mbs (guint level)
{
  switch (level) {
    case 9: case 10: return 396;
    case 11: return 900;
    case 12: case 13: case 20: return 2376;
    case 21: return 4752;
    case 22: case 30: return 8100;
    case 31: return 18000;
    case 32: return 20480;
    case 40: case 41: return 32768;
    case 42: return 34816;
    case 50: return 110400;
    case 51: case 52: return 184320;
    default: return level > 52 ? 696320 : 0;
  }
}

static gint
h264_depth (const guint8 *data, gsize size)
{
  GstH264NalParser *p = gst_h264_nal_parser_new ();
  GstH264DecoderConfigRecord *cfg = NULL;
  gint depth = -1;

  if (gst_h264_parser_parse_decoder_config_record (p, data, size, &cfg) !=
      GST_H264_PARSER_OK)
    goto out;

  for (guint i = 0; i < cfg->sps->len && depth < 0; i++) {
    GstH264NalUnit *nalu = &g_array_index (cfg->sps, GstH264NalUnit, i);
    GstH264SPS sps;

    if (gst_h264_parser_parse_sps (p, nalu, &sps) != GST_H264_PARSER_OK)
      continue;
    if (sps.profile_idc == 66 || sps.pic_order_cnt_type == 2) {
      /* baseline: no B-frames; POC type 2: output order is decoding order
       * (common in IP cameras, whose SPS rarely has bitstream_restriction) */
      depth = 0;
    } else if (sps.vui_parameters_present_flag &&
        sps.vui_parameters.bitstream_restriction_flag) {
      depth = (gint) sps.vui_parameters.num_reorder_frames;
    } else {
      /* Worst case allowed by the level: the whole DPB. */
      guint mbs = (sps.pic_width_in_mbs_minus1 + 1) *
          (sps.pic_height_in_map_units_minus1 + 1) *
          (2 - sps.frame_mbs_only_flag);
      guint max = h264_max_dpb_mbs (sps.level_idc);
      depth = mbs && max ? (gint) CLAMP (max / mbs, 1, 16) : -1;
    }
    gst_h264_sps_clear (&sps);
  }

out:
  if (cfg)
    gst_h264_decoder_config_record_free (cfg);
  gst_h264_nal_parser_free (p);
  return depth;
}

static gint
h265_depth (const guint8 *data, gsize size)
{
  GstH265Parser *p = gst_h265_parser_new ();
  GstH265DecoderConfigRecord *cfg = NULL;
  gint depth = -1;

  if (gst_h265_parser_parse_decoder_config_record (p, data, size, &cfg) !=
      GST_H265_PARSER_OK)
    goto out;

  /* VPS first (the SPS refers to it), then SPS. */
  for (gint pass = 0; pass < 2; pass++) {
    for (guint a = 0; a < cfg->nalu_array->len; a++) {
      GstH265DecoderConfigRecordNalUnitArray *arr =
          &g_array_index (cfg->nalu_array,
          GstH265DecoderConfigRecordNalUnitArray, a);
      for (guint i = 0; i < arr->nalu->len; i++) {
        GstH265NalUnit *nalu = &g_array_index (arr->nalu, GstH265NalUnit, i);
        if (pass == 0 && arr->nal_unit_type == GST_H265_NAL_VPS) {
          GstH265VPS vps;
          gst_h265_parser_parse_vps (p, nalu, &vps);
        } else if (pass == 1 && arr->nal_unit_type == GST_H265_NAL_SPS &&
            depth < 0) {
          GstH265SPS sps;
          if (gst_h265_parser_parse_sps (p, nalu, &sps, FALSE) ==
              GST_H265_PARSER_OK)
            depth = sps.max_num_reorder_pics[sps.max_sub_layers_minus1];
        }
      }
    }
  }

out:
  if (cfg)
    gst_h265_decoder_config_record_free (cfg);
  gst_h265_parser_free (p);
  return depth;
}

gint
ml_reorder_depth (gboolean hevc, GstBuffer *codec_data)
{
  GstMapInfo map;
  gint depth;

  if (!codec_data || !gst_buffer_map (codec_data, &map, GST_MAP_READ))
    return -1;
  depth = hevc ? h265_depth (map.data, map.size) :
      h264_depth (map.data, map.size);
  gst_buffer_unmap (codec_data, &map);
  return depth;
}
