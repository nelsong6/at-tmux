/*
 * at-protocol: the language at-tmux and at-terminal speak to each other, one
 * package both compile (ATT-7). Neither is ever used without the other, so
 * nothing here is for a stranger: a message is what one side needs the other
 * to know, in one encoding, checked by the same code on both sides.
 *
 * A message travels inside the terminal stream as an APC string, ESC _ at;
 * <base64 bytes> ESC \, which a terminal parser already splits out; a side
 * hands the string between ESC _ and ESC \ to at_proto_decode. Pictures go by
 * ID: stored once with the grid of cells the whole picture fills, then placed
 * by ID, any cells of that grid at any screen cells, and dropped by ID.
 */
#ifndef AT_PROTOCOL_H
#define AT_PROTOCOL_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* An APC string starting with this is one of ours. */
#define AT_PROTO_PREFIX "at;"

/* The most a hello's version may be, bytes, without its terminator. */
#define AT_PROTO_VERSION_MAX 63

/*
 * The version of the language this package is, compiled in: the commit the
 * consumer pinned, never typed by hand. Two sides whose versions differ don't
 * speak.
 */
const char *at_proto_version(void);

typedef enum at_proto_kind {
	AT_PROTO_HELLO = 1,		/* the version this side speaks */
	AT_PROTO_IMAGE_STORE = 2,	/* a picture to keep by ID */
	AT_PROTO_IMAGE_PLACE = 3,	/* show a kept picture at cells */
	AT_PROTO_IMAGE_DROP = 4,		/* forget a kept picture */
	AT_PROTO_SPARE_SPACE = 5,	/* where the rows' spare pixels go */
	AT_PROTO_BACKGROUND = 6,		/* the effect behind the window on screen */
	AT_PROTO_EFFECTS = 7		/* the effects a terminal can draw */
} at_proto_kind;

typedef enum at_proto_pixels {
	AT_PROTO_RGB = 3,		/* three bytes a pixel */
	AT_PROTO_RGBA = 4		/* four, the last alpha */
} at_proto_pixels;

typedef struct at_proto_hello {
	char		version[AT_PROTO_VERSION_MAX + 1];
} at_proto_hello;

typedef struct at_proto_image_store {
	uint32_t	id;		/* never 0 */
	uint32_t	width;		/* pixels */
	uint32_t	height;
	uint32_t	cols;		/* the cells the whole picture fills, a grid */
	uint32_t	rows;		/* a placement names cells of */
	at_proto_pixels	format;
	const uint8_t	*pixels;	/* width * height * format bytes, rows top down */
	size_t		len;
} at_proto_image_store;

typedef struct at_proto_image_place {
	uint32_t	id;
	uint32_t	col;		/* the first screen cell, from 0 */
	uint32_t	row;
	uint32_t	src_col;	/* the first cell of the picture's grid shown */
	uint32_t	src_row;
	uint32_t	cols;		/* the cells shown, from both */
	uint32_t	rows;
} at_proto_image_place;

typedef struct at_proto_image_drop {
	uint32_t	id;
} at_proto_image_drop;

/* A spare-space's row when the spare pixels go nowhere in particular. */
#define AT_PROTO_SPARE_NONE 0xffffffffu

/*
 * Where the spare pixels go (ATT-37). A fullscreen terminal's rows are whole
 * pixels, so less than a row is left over; the terminal draws it under the last
 * row unless told to put it above `row`, drawing that row and every one below
 * it that much lower, so the last row meets the window's edge. The row is a
 * screen row from 0 when the server sends it, and a row of the asking pane
 * when a program in a pane sends it to the server. AT_PROTO_SPARE_NONE: under
 * the last row, as with no message at all.
 */
typedef struct at_proto_spare_space {
	uint32_t	row;
} at_proto_spare_space;

/* The most an effect's name may be, bytes, without its terminator. */
#define AT_PROTO_EFFECT_MAX 63

/*
 * The ambience effect drawn behind the window on screen (ATT-43): every tmux
 * window is dealt one, and the server tells a terminal the one for the window
 * it shows whenever that changes. An empty name: no effect, the terminal's
 * plain background.
 */
typedef struct at_proto_background {
	char		effect[AT_PROTO_EFFECT_MAX + 1];
} at_proto_background;

/*
 * The effects a terminal can draw, the names the server deals windows from
 * (ATT-43), sent by the terminal after its hello: `count` names, each at most
 * AT_PROTO_EFFECT_MAX bytes and none empty, one after another in `names`, each
 * ended by '\0'; `len` bytes in all.
 */
typedef struct at_proto_effects {
	uint32_t	count;
	const char	*names;
	size_t		len;
} at_proto_effects;

typedef struct at_proto_msg {
	at_proto_kind	kind;
	union {
		at_proto_hello		hello;
		at_proto_image_store	image_store;
		at_proto_image_place	image_place;
		at_proto_image_drop	image_drop;
		at_proto_spare_space	spare_space;
		at_proto_background	background;
		at_proto_effects	effects;
	} u;
	/* What a decoded message's pointers point into; at_proto_msg_free frees it. */
	void		*owned;
} at_proto_msg;

/*
 * Encode a message as the whole APC string, ESC _ ... ESC \, in a buffer
 * malloc gave, *out_len bytes without a terminator (the buffer has one).
 * Returns 0, or -1 for a message that can't be sent: an unknown kind, a
 * picture whose pixels aren't width * height * format bytes, an ID of 0, a
 * version too long.
 */
int at_proto_encode(const at_proto_msg *msg, char **out, size_t *out_len);

/*
 * Decode an APC string's contents, the bytes between ESC _ and ESC \.
 * Returns 1 for one of ours, decoded into *msg (free it with
 * at_proto_msg_free), 0 for an APC that isn't ours (another protocol's, to be
 * passed on), -1 for one of ours that is malformed.
 */
int at_proto_decode(const char *apc, size_t len, at_proto_msg *msg);

/* Free what a decoded message owns. Safe on one that owns nothing. */
void at_proto_msg_free(at_proto_msg *msg);

/* The name of a kind, for logs. */
const char *at_proto_kind_name(at_proto_kind kind);

#ifdef __cplusplus
}
#endif

#endif /* AT_PROTOCOL_H */
