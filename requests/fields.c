/*
 * Permission to use, copy, modify, and distribute this software for any
 * purpose with or without fee is hereby granted, provided that the above
 * copyright notice and this permission notice appear in all copies.
 *
 * THE SOFTWARE IS PROVIDED "AS IS" AND THE AUTHOR DISCLAIMS ALL WARRANTIES
 * WITH REGARD TO THIS SOFTWARE INCLUDING ALL IMPLIED WARRANTIES OF
 * MERCHANTABILITY AND FITNESS. IN NO EVENT SHALL THE AUTHOR BE LIABLE FOR
 * ANY SPECIAL, DIRECT, INDIRECT, OR CONSEQUENTIAL DAMAGES OR ANY DAMAGES
 * WHATSOEVER RESULTING FROM LOSS OF MIND, USE, DATA OR PROFITS, WHETHER
 * IN AN ACTION OF CONTRACT, NEGLIGENCE OR OTHER TORTIOUS ACTION, ARISING
 * OUT OF OR IN CONNECTION WITH THE USE OR PERFORMANCE OF THIS SOFTWARE.
 */

/*
 * The language's Field list against sessions' format variables, checked when
 * this file compiles (interfaces.md 5.1a, 3): sessions owns its variables
 * (ordos/format-fields.h), and the language's fields (at-fields.h) are the view
 * of them a tool gets. A language field sessions has no variable for fails to
 * compile by the missing name; one whose type differs fails its assert; and
 * the counts must match, so a variable the language lacks fails too. Nothing
 * runs: the file holds only the check.
 */

#include "ordos/format-fields.h"
#include "at-fields.h"

/* A field's type, as both lists spell it. */
enum requests_field_kind {
	REQUESTS_FIELD_KIND_text,
	REQUESTS_FIELD_KIND_number,
	REQUESTS_FIELD_KIND_flag,
	REQUESTS_FIELD_KIND_time,
	REQUESTS_FIELD_KIND_pane,
	REQUESTS_FIELD_KIND_window,
	REQUESTS_FIELD_KIND_session
};

/* Sessions' variables: one constant per name, carrying its type. */
#define REQUESTS_FIELD_TYPE(f, t, T) \
	FORMAT_FIELD_TYPE_##f = REQUESTS_FIELD_KIND_##t,
enum requests_format_field_type {
	FORMAT_FIELDS(REQUESTS_FIELD_TYPE)
	FORMAT_FIELD_TYPE_none_ = -1
};

/* How many each list has. */
#define REQUESTS_FIELD_ONE(f, t, T) + 1
enum {
	REQUESTS_FORMAT_FIELDS = 0 FORMAT_FIELDS(REQUESTS_FIELD_ONE),
	REQUESTS_LANGUAGE_FIELDS = 0 AT_FIELDS(REQUESTS_FIELD_ONE)
};

/* Each language field names its variable, of the same type. */
#define REQUESTS_FIELD_CHECK(f, t, T)					\
	_Static_assert(FORMAT_FIELD_TYPE_##f == REQUESTS_FIELD_KIND_##t,	\
	    "the language's field " #f " is " #t ", sessions' variable is not");
AT_FIELDS(REQUESTS_FIELD_CHECK)

_Static_assert(REQUESTS_FORMAT_FIELDS == REQUESTS_LANGUAGE_FIELDS,
    "sessions' format variables and the language's fields differ in number");
