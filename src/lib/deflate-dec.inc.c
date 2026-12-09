/* ----------- Decoder-specific data structures ----------- */

/* Wrapper format types */
typedef enum {
	WRAP_NONE = 0, /* Raw deflate */
	WRAP_ZLIB = 1, /* zlib header */
	WRAP_GZIP = 2, /* gzip header */
	WRAP_AUTO = 3 /* Auto-detect zlib or gzip */
} wrap_format;

#define INFLATE_ROOT_BITS 9
#define INFLATE_ROOT_SIZE (1u << INFLATE_ROOT_BITS)

/* Root entries carry the code width and symbol. Match entries also carry
 * their extra-bit count and base value in the upper 19 bits. */
#define INFLATE_SYMBOL_MASK 511u
#define INFLATE_EXTRA_SHIFT 13u
#define INFLATE_BASE_SHIFT 17u

typedef struct {
	uint32_t lookup[INFLATE_ROOT_SIZE];
	uint16_t first[16];
	uint16_t base[16];
	uint16_t count[16];
	uint16_t symbols[288];
} inflate_table;

/* Internal state for inflate */
typedef struct {
	/* Input state */
	uint32_t bit_buffer; /* Bit buffer */
	uint32_t bits_in_buffer; /* Number of bits in buffer */
	int final_block; /* Is this the final block? */

	/* Huffman tables */
	inflate_table literals; /* Literal/length codes */
	inflate_table distances; /* Distance codes */
	int fixed_match_lookup;

	/* Current state */
	int state; /* Current state of processing */
	block_type btype; /* Current block type */

	/* Output state */
	uint8_t *window; /* Sliding window for LZ77 */
	uint32_t window_size; /* Size of window */
	uint32_t window_pos; /* Current position in window */
	uint32_t window_have; /* Bytes of history in window (at most window_size) */

	/* Wrapper handling */
	wrap_format wrap; /* Wrapper format */
	int header_done;
	int data_done;
	int trailer_done;
	uint32_t checksum;

	/* Pending copy state (for resuming after output buffer full) */
	int pending_copy; /* Non-zero if there's a pending copy operation */
	int pending_length; /* Remaining bytes to copy */
	int pending_distance; /* Distance for the copy */
	int pending_literal; /* Pending literal byte (-1 if none) */
	uint32_t stored_left; /* Bytes of the current stored block still to copy */
} inflate_state;

/* Append a decoded byte to the sliding window */
static inline void window_put(inflate_state *state, uint8_t byte) {
	state->window[state->window_pos] = byte;
	state->window_pos = (state->window_pos + 1) &(state->window_size - 1);
	if (state->window_have < state->window_size) {
		state->window_have++;
	}
}

static inline uint32_t peek_bits(const z_stream *strm, const inflate_state *state,
		unsigned want, unsigned *have) {
	uint32_t value = state->bit_buffer;
	unsigned bits = state->bits_in_buffer;
	for (unsigned i = 0; bits < want && i < strm->avail_in; i++, bits += 8) {
		value |= (uint32_t)strm->next_in[i] << bits;
	}
	*have = bits;
	return value;
}

static inline void drop_bits(z_stream *strm, inflate_state *state, uint32_t value, unsigned n) {
	unsigned bits = state->bits_in_buffer;
	if (n > bits) {
		unsigned bytes = (n - bits + 7) / 8;
		strm->next_in += bytes;
		strm->avail_in -= bytes;
		strm->total_in += bytes;
		bits += bytes * 8;
	}
	state->bits_in_buffer = bits - n;
	state->bit_buffer = (value >> n) & ((1u << state->bits_in_buffer) - 1);
}

static int get_bits(z_stream *strm, inflate_state *state, unsigned n) {
	unsigned have;
	uint32_t value = peek_bits (strm, state, n, &have);
	if (have < n) {
		return -1;
	}
	drop_bits (strm, state, value, n);
	return value & ((1u << n) - 1);
}

static const uint16_t length_base[] = {
	3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31, 35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258
};

static const uint8_t length_extra[] = {
	0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0
};

static const uint16_t dist_base[] = {
	1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129, 193, 257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577
};

static const uint8_t dist_extra[] = {
	0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6, 7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13
};

typedef enum {
	INFLATE_CODE_LENGTHS,
	INFLATE_LITERALS,
	INFLATE_DISTANCES
} inflate_alphabet;

static inline uint32_t inflate_root_entry(unsigned symbol, unsigned bits, inflate_alphabet alphabet) {
	uint32_t entry = (symbol << 4) | bits;
	if (alphabet == INFLATE_LITERALS && symbol >= 257 && symbol <= 285) {
		entry |= ((uint32_t)length_base[symbol - 257] << INFLATE_BASE_SHIFT) |
			((uint32_t)length_extra[symbol - 257] << INFLATE_EXTRA_SHIFT);
	} else if (alphabet == INFLATE_DISTANCES && symbol < 30) {
		entry |= ((uint32_t)dist_base[symbol] << INFLATE_BASE_SHIFT) |
			((uint32_t)dist_extra[symbol] << INFLATE_EXTRA_SHIFT);
	}
	return entry;
}

static int build_huffman_tree(inflate_table *table, const uint8_t *lengths, int num_codes,
		int complete, inflate_alphabet alphabet) {
	memset (table, 0, sizeof (*table));
	unsigned max_length = 0;
	for (int i = 0; i < num_codes; i++) {
		unsigned len = lengths[i];
		if (len > 15) {
			return Z_DATA_ERROR;
		}
		if (len) {
			table->count[len]++;
			if (len > max_length) {
				max_length = len;
			}
		}
	}
	uint16_t next_code[16] = { 0 };
	uint16_t next_symbol[16] = { 0 };
	int left = 1;
	for (unsigned len = 1; len <= 15; len++) {
		left = (left << 1) - table->count[len];
		if (left < 0) {
			return Z_DATA_ERROR;
		}
		table->first[len] = next_code[len] = (table->first[len - 1] + table->count[len - 1]) << 1;
		table->base[len] = next_symbol[len] = table->base[len - 1] + table->count[len - 1];
	}
	if (left && (complete || max_length > 1)) {
		return Z_DATA_ERROR;
	}
	for (int symbol = 0; symbol < num_codes; symbol++) {
		unsigned len = lengths[symbol];
		if (!len) {
			continue;
		}
		unsigned code = next_code[len]++;
		table->symbols[next_symbol[len]++] = (uint16_t)symbol;
		if (len <= INFLATE_ROOT_BITS) {
			unsigned reversed = 0;
			for (unsigned bit = 0; bit < len; bit++, code >>= 1) {
				reversed = (reversed << 1) | (code & 1);
			}
			uint32_t entry = inflate_root_entry ((unsigned)symbol, len, alphabet);
			for (unsigned i = reversed; i < INFLATE_ROOT_SIZE; i += 1u << len) {
				table->lookup[i] = entry;
			}
		}
	}
	return Z_OK;
}

static inline int decode_symbol(z_stream *strm, inflate_state *state, const inflate_table *table) {
	unsigned have;
	uint32_t value = peek_bits (strm, state, INFLATE_ROOT_BITS, &have);
	unsigned entry = table->lookup[value & (INFLATE_ROOT_SIZE - 1)];
	unsigned len = entry & 15;
	if (len) {
		if (len > have) {
			return Z_BUF_ERROR;
		}
		drop_bits (strm, state, value, len);
		return (int)((entry >> 4) & INFLATE_SYMBOL_MASK);
	}
	value = peek_bits (strm, state, 15, &have);
	unsigned code = 0;
	for (len = 1; len <= 15 && len <= have; len++) {
		code = (code << 1) | ((value >> (len - 1)) & 1);
		unsigned index = code - table->first[len];
		if (index < table->count[len]) {
			drop_bits (strm, state, value, len);
			return table->symbols[table->base[len] + index];
		}
	}
	return have < 15? Z_BUF_ERROR: Z_DATA_ERROR;
}

typedef struct {
	const uint8_t *next_in;
	uInt avail_in;
	uLong total_in;
	uint32_t buffer;
	uint32_t bits;
} inflate_position;

static inline inflate_position save_position(const z_stream *strm, const inflate_state *state) {
	inflate_position pos = {
		strm->next_in, strm->avail_in, strm->total_in, state->bit_buffer, state->bits_in_buffer
	};
	return pos;
}

static int need_input(z_stream *strm, inflate_state *state, inflate_position pos, int flush) {
	strm->next_in = pos.next_in;
	strm->avail_in = pos.avail_in;
	strm->total_in = pos.total_in;
	state->bit_buffer = pos.buffer;
	state->bits_in_buffer = pos.bits;
	return flush == Z_FINISH? Z_DATA_ERROR: Z_BUF_ERROR;
}

/* Read dynamic Huffman tables */
static int read_dynamic_huffman(z_stream *strm, inflate_state *state) {
	/* Read number of literal/length codes */
	int hlit = get_bits (strm, state, 5);
	if (hlit < 0) {
		return Z_BUF_ERROR;
	}
	hlit += 257; /* 257-288 codes, only 286 are valid */

	/* Read number of distance codes */
	int hdist = get_bits (strm, state, 5);
	if (hdist < 0) {
		return Z_BUF_ERROR;
	}
	hdist += 1; /* 1-32 codes */
	if (hlit > 286 || hdist > 30) {
		return Z_DATA_ERROR; /* Too many length or distance symbols */
	}

	/* Read number of code length codes */
	int hclen = get_bits (strm, state, 4);
	if (hclen < 0) {
		return Z_BUF_ERROR;
	}
	hclen += 4; /* 4-19 codes */

	/* Read code lengths for code length alphabet */
	uint8_t cl_lengths[19] = { 0 };
	static const uint8_t cl_order[19] = {
		16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15
	};

	for (int i = 0; i < hclen; i++) {
		int len = get_bits (strm, state, 3);
		if (len < 0) {
			return Z_BUF_ERROR;
		}
		cl_lengths[cl_order[i]] = len;
	}

	/* Build code lengths Huffman tree */
	inflate_table cl_table;
	if (build_huffman_tree (&cl_table, cl_lengths, 19, 1, INFLATE_CODE_LENGTHS) != Z_OK) {
		return Z_DATA_ERROR;
	}

	/* Read literal/length and distance code lengths */
#define LL_LENGTHS_MAX (286 + 30)
	uint8_t ll_lengths[LL_LENGTHS_MAX] = { 0 }; /* Literal/length + distance code lengths */
	int index = 0;
	while (index < hlit + hdist && index < LL_LENGTHS_MAX) {
		int code = decode_symbol (strm, state, &cl_table);
		if (code < 0) {
			return code;
		}

		/* Process code */
		if (code < 16) {
			/* Literal code length */
			ll_lengths[index++] = code;
		} else {
			/* Repeat code */
			uint8_t repeat_value;
			int repeat_count;

			switch (code) {
			case 16: /* Repeat previous code length 3-6 times */
				if (index == 0) {
					return Z_DATA_ERROR; /* No previous code */
				}
				repeat_value = ll_lengths[index - 1];
				repeat_count = get_bits (strm, state, 2);
				if (repeat_count < 0) {
					return Z_BUF_ERROR;
				}
				repeat_count += 3;
				break;

			case 17: /* Repeat zero 3-10 times */
				repeat_value = 0;
				repeat_count = get_bits (strm, state, 3);
				if (repeat_count < 0) {
					return Z_BUF_ERROR;
				}
				repeat_count += 3;
				break;

			case 18: /* Repeat zero 11-138 times */
				repeat_value = 0;
				repeat_count = get_bits (strm, state, 7);
				if (repeat_count < 0) {
					return Z_BUF_ERROR;
				}
				repeat_count += 11;
				break;

			default:
				return Z_DATA_ERROR; /* Should never happen */
			}

			/* Check for index overflow */
			if (index + repeat_count > hlit + hdist || index + repeat_count > LL_LENGTHS_MAX) {
				return Z_DATA_ERROR;
			}

			/* Fill repeated values */
			for (int i = 0; i < repeat_count; i++) {
				ll_lengths[index++] = repeat_value;
			}
		}
	}

	/* Build literal/length Huffman tree */
	if (!ll_lengths[256] || build_huffman_tree (&state->literals, ll_lengths, hlit, 0, INFLATE_LITERALS) != Z_OK) {
		return Z_DATA_ERROR;
	}

	/* Build distance Huffman tree */
	if (build_huffman_tree (&state->distances, ll_lengths + hlit, hdist, 0, INFLATE_DISTANCES) != Z_OK) {
		return Z_DATA_ERROR;
	}

	return Z_OK;
}

/* Read a stored block header; its data is copied by copy_stored_data */
static int read_stored_header(z_stream *strm, inflate_state *state) {
	if (strm->avail_in < 4) {
		return Z_BUF_ERROR;
	}
	state->bits_in_buffer = 0;
	state->bit_buffer = 0;
	uint16_t len = strm->next_in[0] | (strm->next_in[1] << 8);
	uint16_t nlen = strm->next_in[2] | (strm->next_in[3] << 8);
	strm->next_in += 4;
	strm->avail_in -= 4;
	strm->total_in += 4;

	/* Compare length with bitwise complement of nlen while avoiding
	 * signed/unsigned promotion warnings by casting nlen to uint16_t
	 * before applying ~. */
	if (len != (uint16_t) (~ (uint16_t)nlen)) {
		return Z_DATA_ERROR; /* Length check failed */
	}
	state->stored_left = len;
	return Z_OK;
}

static void window_append(inflate_state *state, const uint8_t *data, unsigned n) {
	unsigned size = state->window_size;
	if (n >= size) {
		memcpy (state->window, data + n - size, size);
		state->window_pos = 0;
		state->window_have = size;
		return;
	}
	unsigned first = size - state->window_pos;
	if (first > n) {
		first = n;
	}
	memcpy (state->window + state->window_pos, data, first);
	if (first < n) {
		memcpy (state->window, data + first, n - first);
	}
	state->window_pos = (state->window_pos + n) & (size - 1);
	state->window_have += n;
	if (state->window_have > size) {
		state->window_have = size;
	}
}

/* Copy as much stored data as input and output allow */
static void copy_stored_data(z_stream *strm, inflate_state *state) {
	uint32_t n = state->stored_left;
	if (n > strm->avail_in) {
		n = strm->avail_in;
	}
	if (n > strm->avail_out) {
		n = strm->avail_out;
	}
	if (!n) {
		return;
	}
	memcpy (strm->next_out, strm->next_in, n);
	window_append (state, strm->next_in, n);
	strm->next_in += n;
	strm->avail_in -= n;
	strm->total_in += n;
	strm->next_out += n;
	strm->avail_out -= n;
	strm->total_out += n;
	state->stored_left -= n;
}

/* Populate the fixed alphabets by extending their canonical codes to nine
 * bits, then placing them in bit-reversed lookup order. */
static void init_fixed_huffman(inflate_state *state) {
	unsigned index = 0;
	for (unsigned code = 0; code < INFLATE_ROOT_SIZE; code++) {
		unsigned symbol, bits;
		if (code < 96) {
			symbol = 256 + code / 4;
			bits = 7;
		} else if (code < 384) {
			symbol = code / 2 - 48;
			bits = 8;
		} else if (code < 400) {
			symbol = 280 + code / 2 - 192;
			bits = 8;
		} else {
			symbol = 144 + code - 400;
			bits = 9;
		}
		state->literals.lookup[index] = (symbol << 4) | bits;
		state->distances.lookup[index] = ((code >> 4) << 4) | 5;
		/* Increment the index starting with its most significant bit. */
		unsigned bit = INFLATE_ROOT_SIZE >> 1;
		while (index & bit) {
			index ^= bit;
			bit >>= 1;
		}
		index ^= bit;
	}
	state->fixed_match_lookup = 0;
}

/* Small reads never use the wide decoder. Add fixed-code match metadata
 * only when a read has enough space to use that decoder. */
static void pack_fixed_matches(inflate_state *state) {
	for (unsigned i = 0; i < INFLATE_ROOT_SIZE; i++) {
		uint32_t literal = state->literals.lookup[i];
		uint32_t distance = state->distances.lookup[i];
		state->literals.lookup[i] = inflate_root_entry (literal >> 4, literal & 15, INFLATE_LITERALS);
		state->distances.lookup[i] = inflate_root_entry (distance >> 4, distance & 15, INFLATE_DISTANCES);
	}
	state->fixed_match_lookup = 1;
}

/* ----------- Main decoder API functions ----------- */

/* Gzip header flags */
#define GZIP_FTEXT 0x01
#define GZIP_FHCRC 0x02
#define GZIP_FEXTRA 0x04
#define GZIP_FNAME 0x08
#define GZIP_FCOMMENT 0x10

/* Skip gzip header, returns bytes consumed or -1 on error */
static int64_t skip_gzip_header(const uint8_t *buf, size_t len) {
	if (len < 10) {
		return -1; /* Need at least 10 bytes for minimal gzip header */
	}
	/* Check magic bytes */
	if (buf[0] != 0x1f || buf[1] != 0x8b) {
		return -1; /* Not gzip */
	}
	/* Check compression method (must be deflate = 8) */
	if (buf[2] != 8) {
		return -1;
	}
	uint8_t flags = buf[3];
	if (flags & 0xe0) {
		return -1;
	}
	/* Skip: flags (1), mtime (4), xfl (1), os (1) = 7 bytes after magic+method */
	size_t pos = 10;

	/* Skip extra field if present */
	if (flags & GZIP_FEXTRA) {
		if (pos + 2 > len) {
			return -1;
		}
		uint16_t xlen = buf[pos] | (buf[pos + 1] << 8);
		pos += 2 + xlen;
		if (pos > len) {
			return -1;
		}
	}
	/* Skip original filename if present */
	if (flags & GZIP_FNAME) {
		while (pos < len && buf[pos] != 0) {
			pos++;
		}
		if (pos >= len) {
			return -1;
		}
		pos++; /* Skip the null terminator */
	}
	/* Skip comment if present */
	if (flags & GZIP_FCOMMENT) {
		while (pos < len && buf[pos] != 0) {
			pos++;
		}
		if (pos >= len) {
			return -1;
		}
		pos++; /* Skip the null terminator */
	}
	if (flags & GZIP_FHCRC) {
		if (len - pos < 2) {
			return -1;
		}
		uint16_t expected = (uint16_t)(buf[pos] | (buf[pos + 1] << 8));
		if ((uint16_t)otezip_crc32 (0, buf, pos) != expected) {
			return -1;
		}
		pos += 2;
	}
	return (int64_t)pos;
}

/* Skip zlib header, returns bytes consumed or -1 on error */
static int skip_zlib_header(const uint8_t *buf, size_t len) {
	if (len < 2) {
		return -1;
	}
	/* Check CMF and FLG */
	uint8_t cmf = buf[0];
	uint8_t flg = buf[1];
	/* Check method (must be deflate = 8) */
	if ((cmf & 0x0f) != 8) {
		return -1;
	}
	/* Check header checksum */
	if ((cmf * 256 + flg) % 31 != 0) {
		return -1;
	}
	if (flg & 0x20 || cmf >> 4 > 7) {
		return -1;
	}
	return 2;
}

/* Compatibility wrapper for zlib */
int otezip_inflateInit2_(z_stream *strm, int windowBits, const char *version, int stream_size) {
	(void)version; /* Unused */
	(void)stream_size; /* Unused */
	return otezip_inflateInit2 (strm, windowBits);
}

int otezip_inflateInit2(z_stream *strm, int windowBits) {
	if (!strm) {
		return Z_STREAM_ERROR;
	}

	/* Determine wrapper format from windowBits:
	 * windowBits < 0: raw deflate (no header)
	 * windowBits 8-15: zlib header
	 * windowBits 24-31 (+16): gzip header
	 * windowBits 40-47 (+32): auto-detect zlib or gzip
	 */
	wrap_format wrap = WRAP_NONE;
	int actual_bits = windowBits;
	if (windowBits < 0) {
		wrap = WRAP_NONE;
		actual_bits = windowBits < -15? 15: -windowBits;
	} else if (windowBits >= 40) {
		wrap = WRAP_AUTO;
		actual_bits = windowBits - 32;
	} else if (windowBits >= 24) {
		wrap = WRAP_GZIP;
		actual_bits = windowBits - 16;
	} else {
		wrap = WRAP_ZLIB;
		actual_bits = windowBits;
	}
	if (actual_bits < 8) {
		actual_bits = 8;
	}
	if (actual_bits > 15) {
		actual_bits = 15;
	}
	int window_size = 1 << actual_bits;

	/* Allocate state */
	inflate_state *state = (inflate_state *)calloc (1, sizeof (inflate_state));
	if (!state) {
		return Z_MEM_ERROR;
	}

	/* Allocate window buffer */
	state->window = (uint8_t *)malloc (window_size);
	if (!state->window) {
		free (state);
		return Z_MEM_ERROR;
	}

	/* Initialize state */
	state->window_size = window_size;
	state->window_pos = 0;
	state->window_have = 0;
	state->bit_buffer = 0;
	state->bits_in_buffer = 0;
	state->final_block = 0;
	state->state = 0; /* Start at block header */
	state->wrap = wrap;
	state->header_done = 0;
	state->pending_copy = 0;
	state->pending_length = 0;
	state->pending_distance = 0;
	state->pending_literal = -1;

	strm->state = state;
	strm->total_in = 0;
	strm->total_out = 0;

	return Z_OK;
}

static inline void repeat_match(uint8_t *out, unsigned copied, unsigned size) {
	while (copied < size) {
		unsigned step = copied < size - copied? copied: size - copied;
		memcpy (out + copied, out, step);
		copied += step;
	}
}

static inline void copy_history(const inflate_state *state, uint8_t *out, unsigned back, unsigned size) {
	unsigned pos = (state->window_pos - back) & (state->window_size - 1);
	unsigned first = state->window_size - pos;
	if (first > size) {
		first = size;
	}
	memcpy (out, state->window + pos, first);
	if (first < size) {
		memcpy (out + first, state->window, size - first);
	}
}

/* Helper to copy bytes from sliding window - handles partial copies */
static int do_copy_from_window(z_stream *strm, inflate_state *state, int length, int distance) {
	unsigned n = (unsigned)length < strm->avail_out? (unsigned)length: strm->avail_out;
	if (n) {
		uint8_t *out = strm->next_out;
		unsigned seed = (unsigned)distance < n? (unsigned)distance: n;
		copy_history (state, out, (unsigned)distance, seed);
		repeat_match (out, seed, n);
		window_append (state, out, n);
		strm->next_out += n;
		strm->avail_out -= n;
		strm->total_out += n;
		length -= (int)n;
	}

	if (length > 0) {
		/* Couldn't complete the copy - save state */
		state->pending_copy = 1;
		state->pending_length = length;
		state->pending_distance = distance;
		return Z_OK; /* Need more output space, not an error */
	}

	state->pending_copy = 0;
	return Z_OK;
}

#define INFLATE_MAX_MATCH 258u
#define INFLATE_FAST_BITS (2u * INFLATE_ROOT_BITS + 5u + 13u)

/* The window contains output up to batch_start. Seed the match from the
 * window, the bytes emitted in this batch, or both. */
static void copy_earlier_match(const inflate_state *state, const uint8_t *batch_start,
		uint8_t *out, unsigned back, unsigned distance, unsigned length) {
	unsigned seed = distance < length? distance: length;
	unsigned from_window = back < seed? back: seed;
	copy_history (state, out, back, from_window);
	if (seed > from_window) {
		memcpy (out + from_window, batch_start, seed - from_window);
	}
	repeat_match (out, seed, length);
}

/* Matches have at least three bytes. Use constant-size loads and stores for
 * short nonoverlapping copies, touching only bytes within the match. */
static inline void copy_match_bytes(uint8_t *out, const uint8_t *source, unsigned length) {
	if (length < 8) {
		if (length == 3) {
			memcpy (out, source, 3);
		} else {
			memcpy (out, source, 4);
			memcpy (out + length - 4, source + length - 4, 4);
		}
	} else if (length < 16) {
		memcpy (out, source, 8);
		memcpy (out + length - 8, source + length - 8, 8);
	} else {
		memcpy (out, source, length);
	}
}

/* A pair of root codes and their extra bits fit in 36 bits. Process only complete
 * matches here. Long codes and stream boundaries go through the ordinary decoder. */
static void inflate_fast(z_stream *strm, inflate_state *state, unsigned call_capacity) {
	const uint8_t *in = strm->next_in;
	unsigned input_left = strm->avail_in;
	uint8_t *out = strm->next_out;
	unsigned output_left = strm->avail_out;
	unsigned batch_capacity = output_left;
	unsigned window_size = state->window_size;
	unsigned window_pos = state->window_pos;
	unsigned window_have = state->window_have;
	uint64_t hold = state->bit_buffer;
	unsigned bits = state->bits_in_buffer;
	while (output_left >= INFLATE_MAX_MATCH) {
		if (bits < INFLATE_FAST_BITS) {
			if (input_left < sizeof (uint64_t)) {
				break;
			}
			uint64_t word;
#if defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
			memcpy (&word, in, sizeof (word));
#else
			word = 0;
			for (unsigned i = 0; i < sizeof (word); i++) {
				word |= (uint64_t)in[i] << (8 * i);
			}
#endif
			unsigned bytes = (63 - bits) / 8;
			unsigned more = bytes * 8;
			/* Count only the input bytes we advance past. Any lookahead
			 * above those bits is read again at the next refill. */
			hold |= word << bits;
			bits += more;
			in += bytes;
			input_left -= bytes;
		}

		unsigned entry = state->literals.lookup[hold & (INFLATE_ROOT_SIZE - 1)];
		unsigned used = entry & 15;
		unsigned symbol = (entry >> 4) & INFLATE_SYMBOL_MASK;
		if (!used || symbol == 256 || symbol > 285) {
			break;
		}
		if (symbol < 256) {
			*out++ = (uint8_t)symbol;
			output_left--;
		} else {
			unsigned extra = (entry >> INFLATE_EXTRA_SHIFT) & 15;
			unsigned length = (entry >> INFLATE_BASE_SHIFT) + ((hold >> used) & ((1u << extra) - 1));
			used += extra;

			entry = state->distances.lookup[(hold >> used) & (INFLATE_ROOT_SIZE - 1)];
			unsigned base = entry >> INFLATE_BASE_SHIFT;
			if (!base) {
				break;
			}
			used += entry & 15;
			extra = (entry >> INFLATE_EXTRA_SHIFT) & 15;
			unsigned distance = base + ((hold >> used) & ((1u << extra) - 1));
			used += extra;

			if (distance > window_size) {
				break;
			}
			if (distance <= call_capacity - output_left) {
				const uint8_t *source = out - distance;
				if (distance >= length) {
					copy_match_bytes (out, source, length);
				} else if (distance == 1) {
					memset (out, *source, length);
				} else {
					memcpy (out, source, distance);
					repeat_match (out, distance, length);
				}
			} else {
				unsigned back = distance - (batch_capacity - output_left);
				if (back > window_have) {
					break;
				}
				unsigned pos = (window_pos - back) & (window_size - 1);
				if (length <= back && length <= window_size - pos) {
					copy_match_bytes (out, state->window + pos, length);
				} else {
					copy_earlier_match (state, strm->next_out, out, back, distance, length);
				}
			}
			out += length;
			output_left -= length;
		}
		hold >>= used;
		bits -= used;
	}

	unsigned produced = strm->avail_out - output_left;
	if (produced) {
		window_append (state, strm->next_out, produced);

		/* Hand back whole lookahead bytes. Leave only the unconsumed bits
		 * of the last consumed byte, including at a wrapper trailer. */
		unsigned unread = bits / 8;
		input_left += unread;
		bits &= 7;
		state->bits_in_buffer = bits;
		state->bit_buffer = (uint32_t)hold & ((1u << bits) - 1);
		strm->next_in = in - unread;
		strm->total_in += strm->avail_in - input_left;
		strm->avail_in = input_left;
		strm->next_out = out;
		strm->avail_out = output_left;
		strm->total_out += produced;
	}
}

static int inflate_blocks(z_stream *strm, inflate_state *state, int flush) {
	unsigned call_capacity = strm->avail_out;
	int ret = Z_OK;

	/* Resume any pending literal first */
	if (state->pending_literal >= 0) {
		if (strm->avail_out == 0) {
			return Z_OK; /* Need more output space */
		}
		*strm->next_out++ = (uint8_t)state->pending_literal;
		strm->avail_out--;
		strm->total_out++;
		window_put (state, (uint8_t)state->pending_literal);
		state->pending_literal = -1;
	}

	/* Resume any pending copy operation first */
	if (state->pending_copy) {
		(void)do_copy_from_window (strm, state, state->pending_length, state->pending_distance);
		if (state->pending_copy) {
			return Z_OK; /* Still have pending copy, need more output space */
		}
	}

	/* Main decompression loop - continue even when avail_out is 0
	 * to check for end-of-block marker. The last symbols may already sit
	 * in the bit buffer after the final input byte was loaded. */
	while (strm->avail_in > 0 || state->bits_in_buffer > 0) {
		/* Process based on current state */
		switch (state->state) {
		case 0: { /* Block header */
			int header = get_bits (strm, state, 3);
			if (header < 0) {
				return flush == Z_FINISH? Z_DATA_ERROR: Z_BUF_ERROR;
			}
			state->final_block = header & 1;
			state->btype = (block_type)(header >> 1);
			state->state = 1;
			break;
		}

		case 1: /* Block data */
			/* Process based on block type */
			switch (state->btype) {
			case BLOCK_UNCOMPRESSED:
				ret = read_stored_header (strm, state);
				if (ret != Z_OK) {
					return ret;
				}
				/* Copy the stored data; empty blocks go straight to the next header */
				state->state = state->stored_left? 3: 0;
				break;

			case BLOCK_FIXED:
				/* Initialize fixed Huffman tables */
				init_fixed_huffman (state);
				/* Go to process literals state */
				state->state = 2;
				break;

			case BLOCK_DYNAMIC: {
				inflate_position pos = save_position (strm, state);
				ret = read_dynamic_huffman (strm, state);
				if (ret == Z_BUF_ERROR) {
					return need_input (strm, state, pos, flush);
				}
				if (ret != Z_OK) {
					return ret;
				}
				state->state = 2;
				break;
			}

			case BLOCK_INVALID:
				return Z_DATA_ERROR;
			}
			break;

		case 2: /* Process literals/lengths */
			{
				if (strm->avail_out >= INFLATE_MAX_MATCH && strm->avail_in >= sizeof (uint64_t)) {
					if (state->btype == BLOCK_FIXED && !state->fixed_match_lookup) {
						pack_fixed_matches (state);
					}
					inflate_fast (strm, state, call_capacity);
				}
				inflate_position pos = save_position (strm, state);
				int code = decode_symbol (strm, state, &state->literals);
				if (code < 0) {
					return code == Z_BUF_ERROR? need_input (strm, state, pos, flush): code;
				}

				/* Process the code */
				if (code < 256) {
					/* Literal byte - need output space */
					if (strm->avail_out == 0) {
						state->pending_literal = code;
						return Z_OK; /* Need more output space */
					}
					*strm->next_out++ = (uint8_t)code;
					strm->avail_out--;
					strm->total_out++;

					window_put (state, (uint8_t)code);
				} else if (code == 256) {
					/* End of block */
					state->state = 0; /* Back to block header */
					if (state->final_block) {
						return Z_STREAM_END; /* We're done */
					}
				} else if (code <= 285) {
					/* Length code */
					int length_idx = code - 257;
					int length = length_base[length_idx];
					int extra_bits = length_extra[length_idx];

					if (extra_bits > 0) {
						int extra = get_bits (strm, state, extra_bits);
						if (extra < 0) {
							return need_input (strm, state, pos, flush);
						}
						length += extra;
					}

					int distance_code = decode_symbol (strm, state, &state->distances);
					if (distance_code < 0) {
						return distance_code == Z_BUF_ERROR? need_input (strm, state, pos, flush): distance_code;
					}
					if (distance_code > 29) {
						return Z_DATA_ERROR; /* Distance codes 30-31 are reserved */
					}
					int distance = dist_base[distance_code];
					int dist_extra_bits = dist_extra[distance_code];

					if (dist_extra_bits > 0) {
						int extra = get_bits (strm, state, dist_extra_bits);
						if (extra < 0) {
							return need_input (strm, state, pos, flush);
						}
						distance += extra;
					}

					/* Copy bytes from window */
					if ((uint32_t)distance > state->window_have) {
						return Z_DATA_ERROR; /* Distance too far back */
					}

					/* Copy bytes using helper (handles partial copies) */
					(void)do_copy_from_window (strm, state, length, distance);
					if (state->pending_copy) {
						return Z_OK; /* Need more output space */
					}
				} else {
					/* Invalid code */
					return Z_DATA_ERROR;
				}
			}
			break;

		case 3: /* Stored block data, resumable across calls */
			copy_stored_data (strm, state);
			if (state->stored_left == 0) {
				state->state = 0; /* Move to next block header */
			} else if (strm->avail_out == 0) {
				return Z_OK; /* Need more output space */
			} else {
				return flush == Z_FINISH? Z_DATA_ERROR: Z_BUF_ERROR;
			}
			break;

		default:
			return Z_STREAM_ERROR; /* Invalid state */
		}

		/* Check if we're done */
		if (state->final_block && state->state == 0) {
			return Z_STREAM_END;
		}

		/* Check if we should stop */
		if (flush == Z_FINISH && strm->avail_in == 0 && state->bits_in_buffer == 0) {
			if (!state->final_block || state->state != 0) {
				return Z_BUF_ERROR; /* Need more input to finish */
			}
			return Z_STREAM_END;
		}
	}

	/* If we get here, we've run out of input or output space */
	/* But first check if we've actually finished decompression */
	if (state->final_block && state->state == 0) {
		return Z_STREAM_END;
	}

	if (strm->avail_out == 0) {
		return Z_OK; /* Need more output space, not an error */
	}

	/* We have output space but no input - need more input data */
	return Z_BUF_ERROR;
}

static uint32_t inflate_adler32(uint32_t adler, const uint8_t *data, size_t size) {
	uint32_t a = adler & 0xffffu;
	uint32_t b = adler >> 16;
	while (size) {
		size_t n = size > 5552u? 5552u: size;
		size -= n;
		while (n--) {
			a += *data++;
			b += a;
		}
		a %= 65521u;
		b %= 65521u;
	}
	return (b << 16) | a;
}

static uint32_t inflate_read32(const uint8_t *p, int little_endian) {
	if (little_endian) {
		return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
	}
	return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

int otezip_inflate(z_stream *strm, int flush) {
	if (!strm || !strm->state) {
		return Z_STREAM_ERROR;
	}
	inflate_state *state = (inflate_state *)strm->state;
	if (state->wrap == WRAP_NONE) {
		return inflate_blocks (strm, state, flush);
	}
	if (state->trailer_done) {
		return Z_STREAM_END;
	}
	if (!state->header_done) {
		if (state->wrap == WRAP_AUTO) {
			if (strm->avail_in < 2) {
				return flush == Z_FINISH? Z_DATA_ERROR: Z_BUF_ERROR;
			}
			state->wrap = strm->next_in[0] == 0x1f && strm->next_in[1] == 0x8b? WRAP_GZIP: WRAP_ZLIB;
		}
		int64_t n = state->wrap == WRAP_GZIP?
			skip_gzip_header (strm->next_in, strm->avail_in):
			skip_zlib_header (strm->next_in, strm->avail_in);
		if (n < 0) {
			return flush == Z_FINISH? Z_DATA_ERROR: Z_BUF_ERROR;
		}
		strm->next_in += n;
		strm->avail_in -= (uInt)n;
		strm->total_in += (uLong)n;
		state->checksum = state->wrap == WRAP_ZLIB? 1: 0;
		state->header_done = 1;
	}

	int gzip = state->wrap == WRAP_GZIP;
	if (!state->data_done) {
		const uint8_t *out = strm->next_out;
		uInt before = strm->avail_out;
		int ret = inflate_blocks (strm, state, flush);
		size_t n = before - strm->avail_out;
		state->checksum = gzip? otezip_crc32 (state->checksum, out, n): inflate_adler32 (state->checksum, out, n);
		if (ret != Z_STREAM_END) {
			return ret;
		}
		state->data_done = 1;
	}

	uInt trailer = gzip? 8: 4;
	if (strm->avail_in < trailer) {
		return flush == Z_FINISH? Z_DATA_ERROR: Z_BUF_ERROR;
	}
	if (inflate_read32 (strm->next_in, gzip) != state->checksum ||
		(gzip && inflate_read32 (strm->next_in + 4, 1) != (uint32_t)strm->total_out)) {
		return Z_DATA_ERROR;
	}
	strm->next_in += trailer;
	strm->avail_in -= trailer;
	strm->total_in += trailer;
	state->trailer_done = 1;
	return Z_STREAM_END;
}

int otezip_inflateEnd(z_stream *strm) {
	if (!strm || !strm->state) {
		return Z_STREAM_ERROR;
	}
	inflate_state *state = (inflate_state *)strm->state;
	free (state->window);
	free (state);
	strm->state = NULL;

	return Z_OK;
}
