/*
 *			GPAC - Multimedia Framework C SDK
 *
 *  This file is part of GPAC / G.729 decoder filter, based on bcg729
 *  (https://github.com/BelledonneCommunications/bcg729, Belledonne
 *  Communications, GPL-3.0-or-later).
 *
 *  ITU-T G.729 is 8 kbit/s CS-ACELP speech at 8 kHz: one 10-octet frame per
 *  10 ms (80 samples). bcg729 implements Annex A (the reduced-complexity
 *  coder, interoperable with the main body) and Annex B (voice activity
 *  detection, discontinuous transmission and comfort noise): during silence
 *  the encoder sends 15-bit SID frames, or nothing at all.
 *
 *  Two file forms are read, both without a header and both at 8 kHz mono:
 *
 *  - raw G.729 (.g729): 10-octet frames back to back, as written by ffmpeg's
 *    g729 muxer and by Asterisk. Nothing delimits frames, so a raw file
 *    cannot carry the 2-octet SID frames of Annex B: it is G.729/G.729A with
 *    DTX off.
 *  - the ITU-T serial bitstream (.bit), the form of the ITU test vectors and
 *    of ffmpeg's bit muxer: per frame a sync word (0x6B21, or 0x6B20 for a
 *    frame known to be bad), a count of bits (80 for speech, 15 or 16 for a
 *    SID frame, 0 for an untransmitted one), then one 16-bit word per bit,
 *    0x0081 for 1 and 0x007F for 0, little-endian. A bit word of 0 marks an
 *    erased frame, which the decoder conceals. This is the form that carries
 *    Annex B and frame erasures.
 *
 *  The form is recognised from the data rather than from the extension: a
 *  file whose first frames are all well-formed serial frames is read as
 *  serial, anything else as raw.
 *
 *  G.729D (6.4 kbit/s) and G.729E (11.8 kbit/s) are not implemented by
 *  bcg729: serial frames of those sizes are decoded as erased frames, with a
 *  warning.
 *
 *  The output is 16-bit mono at 8 kHz, known before any data is read, so the
 *  output pid is complete as soon as the input is configured.
 */

#include <gpac/filters.h>
#include <gpac/constants.h>
#include <string.h>

#include "decoder.h"

#define G729DEC_RATE 8000
#define G729DEC_FRAME_SAMPLES 80
#define G729DEC_FRAME_OCTETS 10
/* output sent in packets of one second */
#define G729DEC_PACKET_FRAMES 100

#define ITU_SYNC_GOOD 0x6B21
#define ITU_SYNC_BAD 0x6B20
#define ITU_BIT_0 0x007F
#define ITU_BIT_1 0x0081
/* the longest serial frame G.729 defines, Annex E's 118 bits */
#define ITU_MAX_BITS 118
/* how many frames have to be well-formed before a file is read as serial */
#define ITU_PROBE_FRAMES 8

typedef struct
{
	GF_FilterPid *ipid, *opid;
	bcg729DecoderChannelContextStruct *dec;
	/* position in the input packet, which framing mode makes the whole file */
	u32 pos;
	/* -1: not determined yet, 0: raw frames, 1: ITU-T serial */
	s32 serial;
	u64 cts;
	Bool warned_rate, warned_tail;
} GF_G729DecCtx;

static u32 rl16(const u8 *p)
{
	return (u32)p[0] | ((u32)p[1] << 8);
}

/* A well-formed serial frame at p: a sync word, a bit count G.729 defines,
   then that many words each 0x0081, 0x007F or 0. Returns its length in
   octets, 0 if it is not one. */
static u32 itu_frame_length(const u8 *p, u32 avail)
{
	u32 sync, nbits, i;
	if (avail < 4)
		return 0;
	sync = rl16(p);
	nbits = rl16(p + 2);
	if ((sync != ITU_SYNC_GOOD) && (sync != ITU_SYNC_BAD))
		return 0;
	if ((nbits != 0) && (nbits != 15) && (nbits != 16) && (nbits != 64) && (nbits != 80) && (nbits != ITU_MAX_BITS))
		return 0;
	if (avail < 4 + 2 * nbits)
		return 0;
	for (i = 0; i < nbits; i++)
	{
		u32 w = rl16(p + 4 + 2 * i);
		if ((w != ITU_BIT_0) && (w != ITU_BIT_1) && (w != 0))
			return 0;
	}
	return 4 + 2 * nbits;
}

static Bool itu_probe(const u8 *data, u32 size)
{
	u32 pos = 0, n = 0;
	while ((pos < size) && (n < ITU_PROBE_FRAMES))
	{
		u32 len = itu_frame_length(data + pos, size - pos);
		if (!len)
			return GF_FALSE;
		pos += len;
		n++;
	}
	return n ? GF_TRUE : GF_FALSE;
}

/* Decode one serial frame at data + pos into out. Returns the octets read,
   0 if what is there is not a serial frame (end of the usable data). */
static u32 g729dec_serial_frame(GF_G729DecCtx *ctx, const u8 *data, u32 avail, s16 *out)
{
	u8 bits[G729DEC_FRAME_OCTETS];
	u32 i, sync, nbits;
	Bool erased;
	u32 len = itu_frame_length(data, avail);
	if (!len)
		return 0;
	sync = rl16(data);
	nbits = rl16(data + 2);
	erased = (sync == ITU_SYNC_BAD) ? GF_TRUE : GF_FALSE;

	/* bits are sent most significant first, in the order of the parameters:
	   packing them MSB first into octets gives the RTP payload (RFC 3551
	   4.5.6) that bcg729 parses, for speech and SID frames alike */
	memset(bits, 0, sizeof(bits));
	if ((nbits == 80) || (nbits == 15) || (nbits == 16))
	{
		for (i = 0; i < nbits; i++)
		{
			u32 w = rl16(data + 4 + 2 * i);
			if (!w)
				erased = GF_TRUE;
			else if (w == ITU_BIT_1)
				bits[i >> 3] |= (u8)(0x80 >> (i & 7));
		}
	}
	else if (nbits)
	{
		/* G.729D or E: another decoder; concealed as lost */
		if (!ctx->warned_rate)
		{
			GF_LOG(GF_LOG_WARNING, GF_LOG_CODEC, ("[G729Dec] frame of %u bits (G.729 Annex D or E) not supported, decoded as erased\n", nbits));
			ctx->warned_rate = GF_TRUE;
		}
		erased = GF_TRUE;
	}

	if (erased)
		bcg729Decoder(ctx->dec, NULL, 0, 1, 0, 0, out);
	else if (nbits == 80)
		bcg729Decoder(ctx->dec, bits, G729DEC_FRAME_OCTETS, 0, 0, 0, out);
	else if (nbits)
		/* SID: 15 bits, the 16th (octet mode) is padding */
		bcg729Decoder(ctx->dec, bits, 2, 0, 1, 0, out);
	else
		/* untransmitted frame of a DTX period: the comfort noise goes on with
		   the last SID parameters. bcg729 takes it as an erasure flagged SID,
		   which in a silence period is what Annex B (B.27) prescribes */
		bcg729Decoder(ctx->dec, NULL, 0, 1, 1, 0, out);
	return len;
}

static GF_Err g729dec_configure_pid(GF_Filter *filter, GF_FilterPid *pid, Bool is_remove)
{
	GF_G729DecCtx *ctx = (GF_G729DecCtx *)gf_filter_get_udta(filter);
	if (is_remove)
	{
		if (ctx->opid)
		{
			gf_filter_pid_remove(ctx->opid);
			ctx->opid = NULL;
		}
		ctx->ipid = NULL;
		return GF_OK;
	}
	if (!gf_filter_pid_check_caps(pid))
		return GF_NOT_SUPPORTED;

	ctx->ipid = pid;
	gf_filter_pid_set_framing_mode(pid, GF_TRUE);

	if (!ctx->opid)
		ctx->opid = gf_filter_pid_new(filter);

	/* G.729 has a single geometry, so everything is final here, where GPAC
	   resolves the graph */
	gf_filter_pid_set_property(ctx->opid, GF_PROP_PID_STREAM_TYPE, &PROP_UINT(GF_STREAM_AUDIO));
	gf_filter_pid_set_property(ctx->opid, GF_PROP_PID_CODECID, &PROP_UINT(GF_CODECID_RAW));
	gf_filter_pid_set_property(ctx->opid, GF_PROP_PID_AUDIO_FORMAT, &PROP_UINT(GF_AUDIO_FMT_S16));
	gf_filter_pid_set_property(ctx->opid, GF_PROP_PID_SAMPLE_RATE, &PROP_UINT(G729DEC_RATE));
	gf_filter_pid_set_property(ctx->opid, GF_PROP_PID_TIMESCALE, &PROP_UINT(G729DEC_RATE));
	gf_filter_pid_set_property(ctx->opid, GF_PROP_PID_NUM_CHANNELS, &PROP_UINT(1));
	gf_filter_pid_set_property(ctx->opid, GF_PROP_PID_CHANNEL_LAYOUT, &PROP_LONGUINT(GF_AUDIO_CH_FRONT_CENTER));
	return GF_OK;
}

static GF_Err g729dec_process(GF_Filter *filter)
{
	GF_FilterPacket *pck;
	const u8 *data;
	u32 size;
	GF_G729DecCtx *ctx = (GF_G729DecCtx *)gf_filter_get_udta(filter);

	pck = gf_filter_pid_get_packet(ctx->ipid);
	if (!pck)
	{
		if (gf_filter_pid_is_eos(ctx->ipid))
		{
			gf_filter_pid_set_eos(ctx->opid);
			return GF_EOS;
		}
		return GF_OK;
	}
	data = gf_filter_pck_get_data(pck, &size);
	if (!data || !size)
	{
		gf_filter_pid_drop_packet(ctx->ipid);
		return GF_IO_ERR;
	}

	if (!ctx->dec)
	{
		ctx->dec = initBcg729DecoderChannel();
		if (!ctx->dec)
		{
			gf_filter_pid_drop_packet(ctx->ipid);
			return GF_OUT_OF_MEM;
		}
	}
	if (ctx->serial < 0)
	{
		ctx->serial = itu_probe(data, size) ? 1 : 0;
		GF_LOG(GF_LOG_INFO, GF_LOG_CODEC, ("[G729Dec] %s\n", ctx->serial ? "ITU-T serial bitstream" : "raw 10-octet frames"));
	}

	/* the file is one packet; it is decoded one second at a time, and left
	   in place while the output is blocked, so that a long recording does
	   not queue its whole PCM at once */
	while (ctx->pos < size)
	{
		u8 *output;
		u32 frames = 0;
		GF_FilterPacket *dst_pck;

		if (gf_filter_pid_would_block(ctx->opid))
			return GF_OK;

		dst_pck = gf_filter_pck_new_alloc(ctx->opid, G729DEC_PACKET_FRAMES * G729DEC_FRAME_SAMPLES * 2, &output);
		if (!dst_pck)
		{
			gf_filter_pid_drop_packet(ctx->ipid);
			return GF_OUT_OF_MEM;
		}
		while ((frames < G729DEC_PACKET_FRAMES) && (ctx->pos < size))
		{
			s16 *out = (s16 *)output + frames * G729DEC_FRAME_SAMPLES;
			u32 avail = size - ctx->pos;
			u32 used;
			if (ctx->serial)
			{
				used = g729dec_serial_frame(ctx, data + ctx->pos, avail, out);
			}
			else if (avail >= G729DEC_FRAME_OCTETS)
			{
				bcg729Decoder(ctx->dec, data + ctx->pos, G729DEC_FRAME_OCTETS, 0, 0, 0, out);
				used = G729DEC_FRAME_OCTETS;
			}
			else
				used = 0;
			if (!used)
			{
				if (!ctx->warned_tail)
				{
					GF_LOG(GF_LOG_WARNING, GF_LOG_CODEC, ("[G729Dec] %u trailing octets are not a %s frame, ignored\n", avail, ctx->serial ? "serial" : "10-octet"));
					ctx->warned_tail = GF_TRUE;
				}
				ctx->pos = size;
				break;
			}
			ctx->pos += used;
			frames++;
		}
		if (!frames)
		{
			gf_filter_pck_discard(dst_pck);
			break;
		}
		gf_filter_pck_truncate(dst_pck, frames * G729DEC_FRAME_SAMPLES * 2);
		gf_filter_pck_set_cts(dst_pck, ctx->cts);
		gf_filter_pck_set_duration(dst_pck, frames * G729DEC_FRAME_SAMPLES);
		gf_filter_pck_set_sap(dst_pck, GF_FILTER_SAP_1);
		gf_filter_pck_send(dst_pck);
		ctx->cts += frames * G729DEC_FRAME_SAMPLES;
	}
	gf_filter_pid_drop_packet(ctx->ipid);

	if (!ctx->cts)
	{
		GF_LOG(GF_LOG_ERROR, GF_LOG_CODEC, ("[G729Dec] no G.729 frame in the input\n"));
		return GF_NON_COMPLIANT_BITSTREAM;
	}
	gf_filter_pid_set_eos(ctx->opid);
	return GF_EOS;
}

static GF_Err g729dec_initialize(GF_Filter *filter)
{
	GF_G729DecCtx *ctx = (GF_G729DecCtx *)gf_filter_get_udta(filter);
	ctx->serial = -1;
	return GF_OK;
}

static void g729dec_finalize(GF_Filter *filter)
{
	GF_G729DecCtx *ctx = (GF_G729DecCtx *)gf_filter_get_udta(filter);
	if (ctx->dec)
		closeBcg729DecoderChannel(ctx->dec);
	ctx->dec = NULL;
}

static const GF_FilterCapability G729DecCaps[] =
	{
		CAP_UINT(GF_CAPS_INPUT, GF_PROP_PID_STREAM_TYPE, GF_STREAM_FILE),
		CAP_STRING(GF_CAPS_INPUT, GF_PROP_PID_FILE_EXT, "g729|bit"),
		CAP_STRING(GF_CAPS_INPUT, GF_PROP_PID_MIME, "audio/G729|audio/g729|audio/bit"),
		CAP_UINT(GF_CAPS_OUTPUT, GF_PROP_PID_STREAM_TYPE, GF_STREAM_AUDIO),
		CAP_UINT(GF_CAPS_OUTPUT, GF_PROP_PID_CODECID, GF_CODECID_RAW),
};

GF_FilterRegister G729DecoderRegister = {
	.name = "g729dec",
	GF_FS_SET_DESCRIPTION("G.729 decoder")
		GF_FS_SET_HELP("This filter decodes ITU-T G.729 Annex A/B speech using bcg729, to 16-bit mono at 8 kHz. It reads raw 10-octet frames (.g729) and the ITU-T serial bitstream (.bit), which also carries Annex B silence frames and frame erasures.")
			.private_size = sizeof(GF_G729DecCtx),
	SETCAPS(G729DecCaps),
	.initialize = g729dec_initialize,
	.finalize = g729dec_finalize,
	.configure_pid = g729dec_configure_pid,
	.process = g729dec_process,
};

const GF_FilterRegister *EMSCRIPTEN_KEEPALIVE g729dec_register(GF_FilterSession *session)
{
	return &G729DecoderRegister;
}

#include "filter_register.h"
__attribute__((constructor))
void register_g729dec(void) {
    gf_filter_auto_register("g729dec", g729dec_register);
}
