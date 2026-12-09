/*
Copyright (c) 2015-2016, Apple Inc. All rights reserved.

Redistribution and use in source and binary forms, with or without modification, are permitted provided that the following conditions are met:

1.  Redistributions of source code must retain the above copyright notice, this list of conditions and the following disclaimer.

2.  Redistributions in binary form must reproduce the above copyright notice, this list of conditions and the following disclaimer
    in the documentation and/or other materials provided with the distribution.

3.  Neither the name of the copyright holder(s) nor the names of any contributors may be used to endorse or promote products derived
    from this software without specific prior written permission.

THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS "AS IS" AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT
LIMITED TO, THE IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE ARE DISCLAIMED. IN NO EVENT SHALL THE
COPYRIGHT OWNER OR CONTRIBUTORS BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES
(INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS INTERRUPTION)
HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE)
ARISING IN ANY WAY OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.
*/

/* ZIP method 99 decoder, adapted from Apple's open-source LZFSE
 * (github.com/lzfse/lzfse, e634ca58b4821d9f3d560cdc6df5dec02ffc93fd). */

enum {
	LZFSE_RAW = 0x2d787662, LZFSE_LZVN = 0x6e787662,
	LZFSE_V1 = 0x31787662, LZFSE_V2 = 0x32787662, LZFSE_END = 0x24787662,
	LZFSE_V1_HEADER_SIZE = 772, LZFSE_V2_PREFIX = 32,
	LZFSE_LITERAL_SYMBOLS = 256, LZFSE_LENGTH_SYMBOLS = 20, LZFSE_DISTANCE_SYMBOLS = 64,
	LZFSE_M_FREQ = LZFSE_LENGTH_SYMBOLS,
	LZFSE_D_FREQ = LZFSE_M_FREQ + LZFSE_LENGTH_SYMBOLS,
	LZFSE_LITERAL_FREQ = LZFSE_D_FREQ + LZFSE_DISTANCE_SYMBOLS,
	LZFSE_FREQ_COUNT = LZFSE_LITERAL_FREQ + LZFSE_LITERAL_SYMBOLS,
	LZFSE_LITERAL_STATES = 1024, LZFSE_LENGTH_STATES = 64, LZFSE_DISTANCE_STATES = 256,
	LZFSE_MAX_LITERALS = 40000, LZFSE_MAX_MATCHES = 10000,
	LZFSE_MAX_PAYLOAD = 2 * ((1 << 20) - 1),
	LZFSE_BLOCK_MAX = LZFSE_V1_HEADER_SIZE + LZFSE_MAX_PAYLOAD,
	LZFSE_HISTORY = 1 << 18 /* largest match distance is 262139 */
};

typedef struct {
	uint64_t bits;
	const uint8_t *start, *p;
	unsigned count;
	int invalid;
} lzfse_bits;

typedef struct {
	uint32_t base;
	uint16_t delta;
	uint8_t bits, extra;
} lzfse_symbol;

typedef struct {
	uint8_t window[2 * LZFSE_HISTORY];
	size_t written;
	uint8_t prefix[LZFSE_V2_PREFIX];
	size_t prefix_used;
	uint32_t magic, raw_left, lzvn_left;
	unsigned literal, match, distance;

	/* FSE works backwards. Stage one compressed block and keep the
	 * match reader and decoded literals across zip_fread calls. */
	uint8_t *block;
	size_t block_size, block_used, block_capacity, header_size;
	int fse_ready;
	uint8_t literals[LZFSE_MAX_LITERALS];
	unsigned literal_pos, literal_count, matches_left;
	lzfse_bits lmd;
	unsigned l_state, m_state, d_state;
	lzfse_symbol l_table[LZFSE_LENGTH_STATES], m_table[LZFSE_LENGTH_STATES];
	lzfse_symbol d_table[LZFSE_DISTANCE_STATES], literal_table[LZFSE_LITERAL_STATES];
} otezip_lzfse_stream;

static inline unsigned lzfse_min(unsigned a, unsigned b) {
	return a < b? a: b;
}

static inline uint32_t lzfse_field(uint64_t n, unsigned shift, unsigned width) {
	return (uint32_t)(n >> shift) & (uint32_t)((UINT64_C (1) << width) - 1);
}

static uint64_t lzfse_le64(const uint8_t *p) {
	return otezip_rd32 (p) | ((uint64_t)otezip_rd32 (p + 4) << 32);
}

static inline unsigned lzfse_pull(lzfse_bits *r, unsigned n) {
	if (r->count < n && r->p - r->start >= 4) {
		r->p -= 4;
		r->bits = (r->bits << 32) | otezip_rd32 (r->p);
		r->count += 32;
	}
	while (r->count < n) {
		if (r->p == r->start) {
			r->invalid = 1;
			return 0;
		}
		r->bits = (r->bits << 8) | *--r->p;
		r->count += 8;
	}
	r->count -= n;
	return lzfse_field (r->bits, r->count, n);
}

/* Bits are read backwards. The last byte may have up to seven high pad bits. */
static int lzfse_bits_init(lzfse_bits *r, const uint8_t *p, const uint8_t *end, unsigned pad) {
	*r = (lzfse_bits){ .start = p, .p = end };
	if (pad) {
		if (pad > 7 || p == end) {
			return -1;
		}
		r->bits = *--r->p;
		r->count = 8 - pad;
		if (r->bits >> r->count) {
			return -1;
		}
	}
	return 0;
}

static int lzfse_frequencies(uint16_t *freq, const uint8_t *p, const uint8_t *end) {
	unsigned bits = 0, count = 0;
	for (unsigned i = 0; i < LZFSE_FREQ_COUNT; i++) {
		while (count < 14 && p < end) {
			bits |= (unsigned)*p++ << count;
			count += 8;
		}
		unsigned n, value;
		switch (bits & 3) {
		case 0: n = 2; value = 0; break;
		case 2: n = 2; value = 1; break;
		case 1: n = 3; value = 2 + ((bits >> 2) & 1); break;
		default:
			if (!(bits & 4)) {
				n = 5;
				value = 4 + ((bits >> 3) & 3);
			} else if (!(bits & 8)) {
				n = 8;
				value = 8 + ((bits >> 4) & 15);
			} else {
				n = 14;
				value = 24 + ((bits >> 4) & 1023);
			}
			break;
		}
		if (count < n) {
			return -1;
		}
		freq[i] = (uint16_t)value;
		bits >>= n;
		count -= n;
	}
	return p == end && count < 8? 0: -1;
}

enum { LZFSE_LITERAL, LZFSE_L, LZFSE_M, LZFSE_D };

static int lzfse_make_table(lzfse_symbol *table, unsigned states, const uint16_t *freq,
		unsigned symbols, int kind) {
	static const uint16_t lengths[2][4] = { { 16, 20, 28, 60 }, { 16, 24, 56, 312 } };
	static const uint8_t extra_bits[2][4] = { { 2, 3, 5, 8 }, { 3, 5, 8, 11 } };
	unsigned used = 0;
	for (unsigned i = 0; i < symbols; i++) {
		unsigned f = freq[i];
		if (!f) {
			continue;
		}
		if (f > states - used) {
			return -1;
		}
		unsigned base = i, extra = 0;
		if (kind == LZFSE_D) {
			extra = i / 4;
			base = ((4 + (i & 3)) << extra) - 4;
		} else if ((kind == LZFSE_L || kind == LZFSE_M) && i >= 16) {
			base = lengths[kind - LZFSE_L][i - 16];
			extra = extra_bits[kind - LZFSE_L][i - 16];
		}
		unsigned k = 0;
		while ((f << k) < states) {
			k++;
		}
		unsigned split = ((2 * states) >> k) - f;
		for (unsigned j = 0; j < f; j++) {
			unsigned shift = k, delta;
			if (j < split) {
				delta = ((f + j) << k) - states;
			} else {
				shift--;
				delta = (j - split) << shift;
			}
			table[used++] = (lzfse_symbol){ base, (uint16_t)delta, (uint8_t)(shift + extra), (uint8_t)extra };
		}
	}
	return used == states? 0: -1;
}

static inline unsigned lzfse_value(lzfse_bits *bits, const lzfse_symbol *table, unsigned *state) {
	lzfse_symbol sym = table[*state];
	unsigned value = lzfse_pull (bits, sym.bits);
	*state = sym.delta + (value >> sym.extra);
	return sym.base + lzfse_field (value, 0, sym.extra);
}

static int lzfse_prepare_fse(otezip_lzfse_stream *s) {
	const uint8_t *p = s->block;
	uint16_t freq[LZFSE_FREQ_COUNT];
	unsigned lit_state[4], lit_pad, lmd_pad, lit_size;
	if (s->magic == LZFSE_V1) {
		s->literal_count = otezip_rd32 (p + 12);
		s->matches_left = otezip_rd32 (p + 16);
		lit_size = otezip_rd32 (p + 20);
		lit_pad = 0u - otezip_rd32 (p + 28);
		lmd_pad = 0u - otezip_rd32 (p + 40);
		for (unsigned i = 0; i < 4; i++) {
			lit_state[i] = otezip_rd16 (p + 32 + 2 * i);
		}
		s->l_state = otezip_rd16 (p + 44);
		s->m_state = otezip_rd16 (p + 46);
		s->d_state = otezip_rd16 (p + 48);
		for (unsigned i = 0; i < LZFSE_FREQ_COUNT; i++) {
			freq[i] = otezip_rd16 (p + 50 + 2 * i);
		}
	} else {
		uint64_t a = lzfse_le64 (p + 8), b = lzfse_le64 (p + 16), c = lzfse_le64 (p + 24);
		s->literal_count = lzfse_field (a, 0, 20);
		lit_size = lzfse_field (a, 20, 20);
		s->matches_left = lzfse_field (a, 40, 20);
		lit_pad = 7 - lzfse_field (a, 60, 3);
		lmd_pad = 7 - lzfse_field (b, 60, 3);
		for (unsigned i = 0; i < 4; i++) {
			lit_state[i] = lzfse_field (b, 10 * i, 10);
		}
		s->l_state = lzfse_field (c, 32, 10);
		s->m_state = lzfse_field (c, 42, 10);
		s->d_state = lzfse_field (c, 52, 10);
		if (lzfse_frequencies (freq, p + LZFSE_V2_PREFIX, p + s->header_size) != 0) {
			return -1;
		}
	}
	if (s->literal_count > LZFSE_MAX_LITERALS || (s->literal_count & 3) ||
		s->matches_left > LZFSE_MAX_MATCHES || s->l_state >= LZFSE_LENGTH_STATES ||
		s->m_state >= LZFSE_LENGTH_STATES || s->d_state >= LZFSE_DISTANCE_STATES ||
		lit_pad > 7 || lmd_pad > 7) {
		return -1;
	}

	const uint8_t *literal_start = p + s->header_size;
	const uint8_t *lmd_start = literal_start + lit_size;
	if (s->literal_count) {
		lzfse_bits literal;
		if (lzfse_make_table (s->literal_table, LZFSE_LITERAL_STATES, freq + LZFSE_LITERAL_FREQ,
				LZFSE_LITERAL_SYMBOLS, LZFSE_LITERAL) != 0 ||
			lzfse_bits_init (&literal, literal_start, lmd_start, lit_pad) != 0) {
			return -1;
		}
		for (unsigned i = 0; i < 4; i++) {
			if (lit_state[i] >= LZFSE_LITERAL_STATES) {
				return -1;
			}
		}
		for (unsigned i = 0; i < s->literal_count; i += 4) {
			for (unsigned j = 0; j < 4; j++) {
				s->literals[i + j] = (uint8_t)lzfse_value (&literal, s->literal_table, &lit_state[j]);
			}
		}
		if (literal.invalid) {
			return -1;
		}
	}
	s->literal_pos = 0;
	if (s->matches_left &&
		(lzfse_make_table (s->l_table, LZFSE_LENGTH_STATES, freq, LZFSE_LENGTH_SYMBOLS, LZFSE_L) != 0 ||
		lzfse_make_table (s->m_table, LZFSE_LENGTH_STATES, freq + LZFSE_M_FREQ, LZFSE_LENGTH_SYMBOLS, LZFSE_M) != 0 ||
		lzfse_make_table (s->d_table, LZFSE_DISTANCE_STATES, freq + LZFSE_D_FREQ, LZFSE_DISTANCE_SYMBOLS, LZFSE_D) != 0)) {
		return -1;
	}
	return lzfse_bits_init (&s->lmd, lmd_start, p + s->block_size, lmd_pad);
}

static void lzfse_consume(z_stream *strm, unsigned n) {
	strm->next_in += n;
	strm->avail_in -= n;
	strm->total_in += n;
}

static int lzfse_fill(z_stream *strm, uint8_t *buf, size_t *used, size_t size) {
	if (*used < size && strm->avail_in) {
		unsigned n = lzfse_min (strm->avail_in, (unsigned)(size - *used));
		memcpy (buf + *used, strm->next_in, n);
		*used += n;
		lzfse_consume (strm, n);
	}
	return *used >= size;
}

static int lzfse_next_block(otezip_lzfse_stream *s, z_stream *strm) {
	if (!lzfse_fill (strm, s->prefix, &s->prefix_used, 4)) {
		return Z_BUF_ERROR;
	}
	const uint8_t *p = s->prefix;
	uint32_t magic = otezip_rd32 (p);
	size_t prefix;
	switch (magic) {
	case LZFSE_END: return Z_STREAM_END;
	case LZFSE_RAW: prefix = 8; break;
	case LZFSE_LZVN: prefix = 12; break;
	case LZFSE_V1: prefix = 28; break;
	case LZFSE_V2: prefix = LZFSE_V2_PREFIX; break;
	default: return Z_DATA_ERROR;
	}
	if (!lzfse_fill (strm, s->prefix, &s->prefix_used, prefix)) {
		return Z_BUF_ERROR;
	}

	if (magic == LZFSE_LZVN) {
		s->lzvn_left = otezip_rd32 (p + 8);
	} else if (magic == LZFSE_V1 || magic == LZFSE_V2) {
		uint64_t payload;
		size_t header_size;
		if (magic == LZFSE_V1) {
			header_size = LZFSE_V1_HEADER_SIZE;
			payload = (uint64_t)otezip_rd32 (p + 20) + otezip_rd32 (p + 24);
			if (payload != otezip_rd32 (p + 8)) {
				return Z_DATA_ERROR;
			}
		} else {
			header_size = otezip_rd32 (p + 24);
			if (header_size < prefix || header_size > prefix + 2 * LZFSE_FREQ_COUNT) {
				return Z_DATA_ERROR;
			}
			payload = lzfse_field (lzfse_le64 (p + 8), 20, 20) +
				lzfse_field (lzfse_le64 (p + 16), 40, 20);
		}
		if (payload > LZFSE_MAX_PAYLOAD) {
			return Z_DATA_ERROR;
		}
		s->header_size = header_size;
		s->block_size = header_size + (size_t)payload;
		s->block_used = prefix;
		s->fse_ready = 0;
	}
	s->prefix_used = 0;
	s->raw_left = otezip_rd32 (p + 4);
	s->distance = 0;
	s->magic = magic;
	return Z_OK;
}

static int lzfse_fse_op(otezip_lzfse_stream *s, z_stream *strm) {
	if (!s->fse_ready) {
		/* Input arriving so far bounds the allocation even for a
		 * truncated block with an inflated compressed size. */
		size_t prefix = s->magic == LZFSE_V1? 28: LZFSE_V2_PREFIX;
		size_t target = s->block_used +
			lzfse_min (strm->avail_in, (unsigned)(s->block_size - s->block_used));
		if (target > s->block_capacity) {
			uint8_t *block = realloc (s->block, target);
			if (!block) {
				return Z_MEM_ERROR;
			}
			s->block = block;
			s->block_capacity = target;
		}
		if (s->block_used == prefix) {
			memcpy (s->block, s->prefix, prefix);
		}
		if (!lzfse_fill (strm, s->block, &s->block_used, s->block_size)) {
			return Z_BUF_ERROR;
		}
		if (lzfse_prepare_fse (s) != 0) {
			return Z_DATA_ERROR;
		}
		s->fse_ready = 1;
	}
	if (!s->matches_left) {
		return s->literal_count - s->literal_pos <= 3? Z_STREAM_END: Z_DATA_ERROR;
	}
	s->matches_left--;
	s->literal = lzfse_value (&s->lmd, s->l_table, &s->l_state);
	s->match = lzfse_value (&s->lmd, s->m_table, &s->m_state);
	unsigned d = lzfse_value (&s->lmd, s->d_table, &s->d_state);
	if (d) {
		s->distance = d;
	}
	return s->lmd.invalid || s->literal > s->literal_count - s->literal_pos? Z_DATA_ERROR: Z_OK;
}

static int lzfse_lzvn_op(otezip_lzfse_stream *s, z_stream *strm) {
	const uint8_t *p = strm->next_in;
	if (!s->lzvn_left) {
		return Z_DATA_ERROR;
	}
	if (!strm->avail_in) {
		return Z_BUF_ERROR;
	}
	unsigned op = p[0], low = op & 7, n = 1;
	if (op == 6) {
		n = 8; /* end opcode and its padding */
	} else if ((op >= 0xa0 && op < 0xc0) || (op < 0xe0 && low == 7)) {
		n = 3;
	} else if (op == 0xe0 || op == 0xf0 || (op < 0xe0 && low < 6)) {
		n = 2;
	}
	if (s->lzvn_left < n) {
		return Z_DATA_ERROR;
	}
	if (strm->avail_in < n) {
		return Z_BUF_ERROR;
	}

	if (op >= 0xe0) {
		unsigned len = (op & 15)? op & 15: p[1] + 16u;
		if (op < 0xf0) {
			s->literal = len;
		} else {
			s->match = len;
		}
	} else if (op >= 0xa0 && op < 0xc0) {
		unsigned d = otezip_rd16 (p + 1);
		s->literal = (op >> 3) & 3;
		s->match = (((op & 7) << 2) | (d & 3)) + 3;
		s->distance = d >> 2;
		if (!s->distance) {
			return Z_DATA_ERROR;
		}
	} else if (op != 6 && op != 14 && op != 22) {
		if ((op >= 0x70 && op < 0x80) || op >= 0xd0 || (low == 6 && op < 0x40)) {
			return Z_DATA_ERROR;
		}
		s->literal = op >> 6;
		s->match = ((op >> 3) & 7) + 3;
		if (low != 6) {
			s->distance = low == 7? otezip_rd16 (p + 1): (low << 8) | p[1];
			if (!s->distance) {
				return Z_DATA_ERROR;
			}
		}
	}
	s->lzvn_left -= n;
	lzfse_consume (strm, n);
	if (op == 6) {
		return s->lzvn_left? Z_DATA_ERROR: Z_STREAM_END;
	}
	return s->literal > s->lzvn_left? Z_DATA_ERROR: Z_OK;
}

static void lzfse_copy_match(uint8_t *dst, unsigned distance, unsigned n) {
	if (distance == 1) {
		memset (dst, dst[-1], n);
		return;
	}
	unsigned copied = lzfse_min (n, distance);
	memcpy (dst, dst - distance, copied);
	while (copied < n) {
		unsigned step = lzfse_min (copied, n - copied);
		memcpy (dst + copied, dst, step);
		copied += step;
	}
}

static size_t otezip_lzfse_buffer_charge(uint32_t input_size) {
	return sizeof (otezip_lzfse_stream) + lzfse_min (input_size, LZFSE_BLOCK_MAX);
}

static int otezip_lzfse_decode_init(z_stream *strm) {
	strm->state = calloc (1, sizeof (otezip_lzfse_stream));
	return strm->state? Z_OK: Z_MEM_ERROR;
}

static int otezip_lzfse_decode_end(z_stream *strm) {
	otezip_lzfse_stream *s = strm->state;
	if (s) {
		free (s->block);
		free (s);
		strm->state = NULL;
	}
	return Z_OK;
}

static int otezip_lzfse_decode(z_stream *strm, int flush) {
	otezip_lzfse_stream *s = strm->state;
	for (;;) {
		if (!s->magic) {
			int ret = lzfse_next_block (s, strm);
			if (ret != Z_OK) {
				return ret == Z_BUF_ERROR && flush == Z_FINISH? Z_DATA_ERROR: ret;
			}
		}
		if (!strm->avail_out) {
			return Z_OK;
		}
		if (s->magic == LZFSE_RAW && !s->raw_left) {
			s->magic = 0;
			continue;
		}
		if (s->magic != LZFSE_RAW && !s->literal && !s->match) {
			int ret = s->magic == LZFSE_LZVN? lzfse_lzvn_op (s, strm): lzfse_fse_op (s, strm);
			if (ret == Z_STREAM_END) {
				if (s->raw_left) {
					return Z_DATA_ERROR;
				}
				s->magic = 0;
				continue;
			}
			if (ret != Z_OK) {
				return ret == Z_BUF_ERROR && flush == Z_FINISH? Z_DATA_ERROR: ret;
			}
			if (s->literal + s->match > s->raw_left) {
				return Z_DATA_ERROR;
			}
			if (!s->literal && !s->match) {
				continue;
			}
		}

		if (s->written == sizeof (s->window)) {
			memmove (s->window, s->window + LZFSE_HISTORY, LZFSE_HISTORY);
			s->written = LZFSE_HISTORY;
		}
		uint8_t *dst = s->window + s->written;
		unsigned n = lzfse_min (strm->avail_out, (unsigned)(sizeof (s->window) - s->written));
		if (s->magic == LZFSE_RAW || (s->magic == LZFSE_LZVN && s->literal)) {
			unsigned left = s->magic == LZFSE_RAW? s->raw_left: s->literal;
			n = lzfse_min (n, lzfse_min (left, strm->avail_in));
			if (!n) {
				return flush == Z_FINISH? Z_DATA_ERROR: Z_BUF_ERROR;
			}
			memcpy (dst, strm->next_in, n);
			lzfse_consume (strm, n);
			if (s->magic == LZFSE_LZVN) {
				s->literal -= n;
				s->lzvn_left -= n;
			}
		} else if (s->literal) {
			n = lzfse_min (n, s->literal);
			memcpy (dst, s->literals + s->literal_pos, n);
			s->literal_pos += n;
			s->literal -= n;
		} else {
			if (!s->distance || s->distance > s->written) {
				return Z_DATA_ERROR;
			}
			n = lzfse_min (n, s->match);
			lzfse_copy_match (dst, s->distance, n);
			s->match -= n;
		}
		memcpy (strm->next_out, dst, n);
		strm->next_out += n;
		strm->avail_out -= n;
		strm->total_out += n;
		s->written += n;
		s->raw_left -= n;
	}
}
