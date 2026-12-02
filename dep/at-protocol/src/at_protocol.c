#include "at_protocol.h"

#include <stdlib.h>
#include <string.h>

#ifndef AT_PROTOCOL_VERSION
#define AT_PROTOCOL_VERSION "unversioned"
#endif

const char *
at_proto_version(void)
{
	return AT_PROTOCOL_VERSION;
}

const char *
at_proto_kind_name(at_proto_kind kind)
{
	switch (kind) {
	case AT_PROTO_HELLO: return "hello";
	case AT_PROTO_IMAGE_STORE: return "image-store";
	case AT_PROTO_IMAGE_PLACE: return "image-place";
	case AT_PROTO_IMAGE_DROP: return "image-drop";
	case AT_PROTO_SPARE_SPACE: return "spare-space";
	case AT_PROTO_BACKGROUND: return "background";
	case AT_PROTO_EFFECTS: return "effects";
	}
	return "unknown";
}

/*
 * The bytes of a message, before base64: a kind byte, then its fields, each
 * number four bytes little-endian; a hello's version is a length byte and
 * the bytes; a picture's pixels follow their length. A background's effect
 * is a length byte and the bytes, as a hello's version is; the effects are
 * their count, then the names' length and the names, each ended by '\0'.
 */

/* 0 when names holds exactly count good effect names, each ended by '\0'. */
static int
check_effects(uint32_t count, const char *names, size_t len)
{
	size_t		 i = 0, n;
	uint32_t	 seen = 0;

	if (len != 0 && names == NULL)
		return (-1);
	while (i < len) {
		n = 0;
		while (i + n < len && names[i + n] != '\0')
			n++;
		if (i + n == len || n == 0 || n > AT_PROTO_EFFECT_MAX)
			return (-1);
		i += n + 1;
		seen++;
	}
	return (seen == count ? 0 : -1);
}

struct buf {
	uint8_t	*p;
	size_t	 len;
	size_t	 cap;
	int	 failed;
};

static void
put(struct buf *b, const void *data, size_t n)
{
	if (b->failed)
		return;
	if (b->len + n > b->cap) {
		size_t	 cap = b->cap ? b->cap * 2 : 64;
		uint8_t	*p;

		while (cap < b->len + n)
			cap *= 2;
		if ((p = realloc(b->p, cap)) == NULL) {
			b->failed = 1;
			return;
		}
		b->p = p;
		b->cap = cap;
	}
	memcpy(b->p + b->len, data, n);
	b->len += n;
}

static void
put_u8(struct buf *b, uint8_t v)
{
	put(b, &v, 1);
}

static void
put_u32(struct buf *b, uint32_t v)
{
	uint8_t	le[4];

	le[0] = (uint8_t)v;
	le[1] = (uint8_t)(v >> 8);
	le[2] = (uint8_t)(v >> 16);
	le[3] = (uint8_t)(v >> 24);
	put(b, le, 4);
}

static int
message_bytes(const at_proto_msg *msg, struct buf *b)
{
	const at_proto_image_store	*s;
	size_t				 want, n;

	switch (msg->kind) {
	case AT_PROTO_HELLO:
		n = strlen(msg->u.hello.version);
		if (n > AT_PROTO_VERSION_MAX)
			return (-1);
		put_u8(b, AT_PROTO_HELLO);
		put_u8(b, (uint8_t)n);
		put(b, msg->u.hello.version, n);
		return (0);
	case AT_PROTO_IMAGE_STORE:
		s = &msg->u.image_store;
		if (s->id == 0 || s->width == 0 || s->height == 0 ||
		    s->cols == 0 || s->rows == 0)
			return (-1);
		if (s->format != AT_PROTO_RGB && s->format != AT_PROTO_RGBA)
			return (-1);
		want = (size_t)s->width * s->height * (size_t)s->format;
		if (s->len != want || (s->pixels == NULL && want != 0))
			return (-1);
		if (want > UINT32_MAX)
			return (-1);
		put_u8(b, AT_PROTO_IMAGE_STORE);
		put_u32(b, s->id);
		put_u32(b, s->width);
		put_u32(b, s->height);
		put_u32(b, s->cols);
		put_u32(b, s->rows);
		put_u8(b, (uint8_t)s->format);
		put_u32(b, (uint32_t)want);
		put(b, s->pixels, want);
		return (0);
	case AT_PROTO_IMAGE_PLACE:
		if (msg->u.image_place.id == 0 || msg->u.image_place.cols == 0 ||
		    msg->u.image_place.rows == 0)
			return (-1);
		put_u8(b, AT_PROTO_IMAGE_PLACE);
		put_u32(b, msg->u.image_place.id);
		put_u32(b, msg->u.image_place.col);
		put_u32(b, msg->u.image_place.row);
		put_u32(b, msg->u.image_place.src_col);
		put_u32(b, msg->u.image_place.src_row);
		put_u32(b, msg->u.image_place.cols);
		put_u32(b, msg->u.image_place.rows);
		return (0);
	case AT_PROTO_IMAGE_DROP:
		if (msg->u.image_drop.id == 0)
			return (-1);
		put_u8(b, AT_PROTO_IMAGE_DROP);
		put_u32(b, msg->u.image_drop.id);
		return (0);
	case AT_PROTO_SPARE_SPACE:
		put_u8(b, AT_PROTO_SPARE_SPACE);
		put_u32(b, msg->u.spare_space.row);
		return (0);
	case AT_PROTO_BACKGROUND:
		n = strlen(msg->u.background.effect);
		if (n > AT_PROTO_EFFECT_MAX)
			return (-1);
		put_u8(b, AT_PROTO_BACKGROUND);
		put_u8(b, (uint8_t)n);
		put(b, msg->u.background.effect, n);
		return (0);
	case AT_PROTO_EFFECTS:
		if (msg->u.effects.len > UINT32_MAX ||
		    check_effects(msg->u.effects.count, msg->u.effects.names,
		    msg->u.effects.len) != 0)
			return (-1);
		put_u8(b, AT_PROTO_EFFECTS);
		put_u32(b, msg->u.effects.count);
		put_u32(b, (uint32_t)msg->u.effects.len);
		put(b, msg->u.effects.names, msg->u.effects.len);
		return (0);
	}
	return (-1);
}

static const char b64[] =
    "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

/* The base64 of n bytes into out, which has room for 4 * ((n + 2) / 3). */
static size_t
base64_encode(const uint8_t *in, size_t n, char *out)
{
	size_t	i, o = 0;
	uint32_t v;

	for (i = 0; i + 2 < n; i += 3) {
		v = ((uint32_t)in[i] << 16) | ((uint32_t)in[i + 1] << 8) | in[i + 2];
		out[o++] = b64[v >> 18];
		out[o++] = b64[(v >> 12) & 63];
		out[o++] = b64[(v >> 6) & 63];
		out[o++] = b64[v & 63];
	}
	if (n - i == 1) {
		v = (uint32_t)in[i] << 16;
		out[o++] = b64[v >> 18];
		out[o++] = b64[(v >> 12) & 63];
		out[o++] = '=';
		out[o++] = '=';
	} else if (n - i == 2) {
		v = ((uint32_t)in[i] << 16) | ((uint32_t)in[i + 1] << 8);
		out[o++] = b64[v >> 18];
		out[o++] = b64[(v >> 12) & 63];
		out[o++] = b64[(v >> 6) & 63];
		out[o++] = '=';
	}
	return (o);
}

static int
base64_value(char c)
{
	if (c >= 'A' && c <= 'Z')
		return (c - 'A');
	if (c >= 'a' && c <= 'z')
		return (c - 'a' + 26);
	if (c >= '0' && c <= '9')
		return (c - '0' + 52);
	if (c == '+')
		return (62);
	if (c == '/')
		return (63);
	return (-1);
}

/*
 * The bytes of base64 text into out, which has room for 3 * (n / 4); the
 * bytes decoded, or (size_t)-1 for text that isn't base64.
 */
static size_t
base64_decode(const char *in, size_t n, uint8_t *out)
{
	size_t	 i, o = 0;
	int	 a, b, c, d;

	if (n % 4 != 0)
		return ((size_t)-1);
	for (i = 0; i < n; i += 4) {
		a = base64_value(in[i]);
		b = base64_value(in[i + 1]);
		c = in[i + 2] == '=' ? -2 : base64_value(in[i + 2]);
		d = in[i + 3] == '=' ? -2 : base64_value(in[i + 3]);
		if (a < 0 || b < 0 || c == -1 || d == -1)
			return ((size_t)-1);
		if ((c == -2 && d != -2) || (c == -2 && i + 4 != n) ||
		    (d == -2 && i + 4 != n))
			return ((size_t)-1);
		out[o++] = (uint8_t)((a << 2) | (b >> 4));
		if (c != -2)
			out[o++] = (uint8_t)((b << 4) | (c >> 2));
		if (d != -2)
			out[o++] = (uint8_t)((c << 6) | d);
	}
	return (o);
}

int
at_proto_encode(const at_proto_msg *msg, char **out, size_t *out_len)
{
	struct buf	 b;
	size_t		 prefix = sizeof(AT_PROTO_PREFIX) - 1, n;
	char		*s;

	*out = NULL;
	*out_len = 0;
	memset(&b, 0, sizeof b);
	if (message_bytes(msg, &b) != 0 || b.failed) {
		free(b.p);
		return (-1);
	}
	n = 2 + prefix + 4 * ((b.len + 2) / 3) + 2;
	if ((s = malloc(n + 1)) == NULL) {
		free(b.p);
		return (-1);
	}
	s[0] = '\033';
	s[1] = '_';
	memcpy(s + 2, AT_PROTO_PREFIX, prefix);
	n = 2 + prefix + base64_encode(b.p, b.len, s + 2 + prefix);
	s[n++] = '\033';
	s[n++] = '\\';
	s[n] = '\0';
	free(b.p);
	*out = s;
	*out_len = n;
	return (0);
}

struct reader {
	const uint8_t	*p;
	size_t		 left;
	int		 failed;
};

static uint8_t
get_u8(struct reader *r)
{
	if (r->left < 1) {
		r->failed = 1;
		return (0);
	}
	r->left--;
	return (*r->p++);
}

static uint32_t
get_u32(struct reader *r)
{
	uint32_t	v;

	if (r->left < 4) {
		r->failed = 1;
		return (0);
	}
	v = (uint32_t)r->p[0] | ((uint32_t)r->p[1] << 8) |
	    ((uint32_t)r->p[2] << 16) | ((uint32_t)r->p[3] << 24);
	r->p += 4;
	r->left -= 4;
	return (v);
}

static const uint8_t *
get_bytes(struct reader *r, size_t n)
{
	const uint8_t	*p = r->p;

	if (r->left < n) {
		r->failed = 1;
		return (NULL);
	}
	r->p += n;
	r->left -= n;
	return (p);
}

int
at_proto_decode(const char *apc, size_t len, at_proto_msg *msg)
{
	size_t			 prefix = sizeof(AT_PROTO_PREFIX) - 1, n, want;
	uint8_t			*bytes;
	struct reader		 r;
	at_proto_image_store	*s;
	const uint8_t		*p;
	uint32_t		 plen;

	memset(msg, 0, sizeof *msg);
	if (len < prefix || memcmp(apc, AT_PROTO_PREFIX, prefix) != 0)
		return (0);
	apc += prefix;
	len -= prefix;

	if ((bytes = malloc(3 * (len / 4) + 1)) == NULL)
		return (-1);
	if ((n = base64_decode(apc, len, bytes)) == (size_t)-1)
		goto bad;
	r.p = bytes;
	r.left = n;
	r.failed = 0;

	msg->kind = (at_proto_kind)get_u8(&r);
	switch (msg->kind) {
	case AT_PROTO_HELLO:
		n = get_u8(&r);
		if (n > AT_PROTO_VERSION_MAX || (p = get_bytes(&r, n)) == NULL)
			goto bad;
		memcpy(msg->u.hello.version, p, n);
		msg->u.hello.version[n] = '\0';
		break;
	case AT_PROTO_IMAGE_STORE:
		s = &msg->u.image_store;
		s->id = get_u32(&r);
		s->width = get_u32(&r);
		s->height = get_u32(&r);
		s->cols = get_u32(&r);
		s->rows = get_u32(&r);
		s->format = (at_proto_pixels)get_u8(&r);
		plen = get_u32(&r);
		if (r.failed || s->id == 0 || s->width == 0 || s->height == 0 ||
		    s->cols == 0 || s->rows == 0)
			goto bad;
		if (s->format != AT_PROTO_RGB && s->format != AT_PROTO_RGBA)
			goto bad;
		want = (size_t)s->width * s->height * (size_t)s->format;
		if (plen != want || (p = get_bytes(&r, plen)) == NULL)
			goto bad;
		s->pixels = p;
		s->len = plen;
		break;
	case AT_PROTO_IMAGE_PLACE:
		msg->u.image_place.id = get_u32(&r);
		msg->u.image_place.col = get_u32(&r);
		msg->u.image_place.row = get_u32(&r);
		msg->u.image_place.src_col = get_u32(&r);
		msg->u.image_place.src_row = get_u32(&r);
		msg->u.image_place.cols = get_u32(&r);
		msg->u.image_place.rows = get_u32(&r);
		if (msg->u.image_place.id == 0 || msg->u.image_place.cols == 0 ||
		    msg->u.image_place.rows == 0)
			goto bad;
		break;
	case AT_PROTO_IMAGE_DROP:
		msg->u.image_drop.id = get_u32(&r);
		if (msg->u.image_drop.id == 0)
			goto bad;
		break;
	case AT_PROTO_SPARE_SPACE:
		msg->u.spare_space.row = get_u32(&r);
		break;
	case AT_PROTO_BACKGROUND:
		n = get_u8(&r);
		if (n > AT_PROTO_EFFECT_MAX || (p = get_bytes(&r, n)) == NULL)
			goto bad;
		memcpy(msg->u.background.effect, p, n);
		msg->u.background.effect[n] = '\0';
		if (strlen(msg->u.background.effect) != n)
			goto bad;
		break;
	case AT_PROTO_EFFECTS:
		msg->u.effects.count = get_u32(&r);
		plen = get_u32(&r);
		if (r.failed || (p = get_bytes(&r, plen)) == NULL)
			goto bad;
		if (check_effects(msg->u.effects.count, (const char *)p, plen) != 0)
			goto bad;
		msg->u.effects.names = (const char *)p;
		msg->u.effects.len = plen;
		break;
	default:
		goto bad;
	}
	if (r.failed || r.left != 0)
		goto bad;
	msg->owned = bytes;
	return (1);

bad:
	free(bytes);
	memset(msg, 0, sizeof *msg);
	return (-1);
}

void
at_proto_msg_free(at_proto_msg *msg)
{
	free(msg->owned);
	memset(msg, 0, sizeof *msg);
}
