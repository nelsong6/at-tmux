// The frames on a client's connection (tmux-protocol.h's messages, proc.c's imsg framing) and a
// connection's peer (proc.c's tmuxpeer).
//
// A frame is one imsg: a 16-byte header of four little-endian u32s (type, length with the header,
// peer id 0, the sender's pid), then the payload. Tools speak the same framing (the language's
// transport), so it stays byte for byte. imsg marks a frame carrying a descriptor in the length's
// top bit; nothing passes descriptors any more, and the mark is masked when read.
#ifndef SESSIONS_PROTO_H
#define SESSIONS_PROTO_H

#include "base.h"

#include "platform/ipc.h"

// Protocol version (PROTOCOL_VERSION). No role checks another's: they are one build.
#define SESSIONS_PROTOCOL_VERSION 8u

enum sessions_msg : uint32_t {
    SESSIONS_MSG_VERSION = 12,

    SESSIONS_MSG_IDENTIFY_FLAGS = 100,
    SESSIONS_MSG_IDENTIFY_TERM = 101,
    SESSIONS_MSG_IDENTIFY_TTYNAME = 102,
    SESSIONS_MSG_IDENTIFY_OLDCWD = 103,
    SESSIONS_MSG_IDENTIFY_STDIN = 104,
    SESSIONS_MSG_IDENTIFY_ENVIRON = 105,
    SESSIONS_MSG_IDENTIFY_DONE = 106,
    SESSIONS_MSG_IDENTIFY_CLIENTPID = 107,
    SESSIONS_MSG_IDENTIFY_CWD = 108,
    SESSIONS_MSG_IDENTIFY_FEATURES = 109,
    SESSIONS_MSG_IDENTIFY_STDOUT = 110,
    SESSIONS_MSG_IDENTIFY_LONGFLAGS = 111,
    SESSIONS_MSG_IDENTIFY_TERMINFO = 112,
    SESSIONS_MSG_IDENTIFY_TTYTOKEN = 113,

    SESSIONS_MSG_COMMAND = 200,
    SESSIONS_MSG_DETACH = 201,
    SESSIONS_MSG_DETACHKILL = 202,
    SESSIONS_MSG_EXIT = 203,
    SESSIONS_MSG_EXITED = 204,
    SESSIONS_MSG_EXITING = 205,
    SESSIONS_MSG_LOCK = 206,
    SESSIONS_MSG_READY = 207,
    SESSIONS_MSG_RESIZE = 208,
    SESSIONS_MSG_SHELL = 209,
    SESSIONS_MSG_SHUTDOWN = 210,
    SESSIONS_MSG_OLDSTDERR = 211,
    SESSIONS_MSG_OLDSTDIN = 212,
    SESSIONS_MSG_OLDSTDOUT = 213,
    SESSIONS_MSG_SUSPEND = 214,
    SESSIONS_MSG_UNLOCK = 215,
    SESSIONS_MSG_WAKEUP = 216,
    SESSIONS_MSG_EXEC = 217,
    SESSIONS_MSG_FLAGS = 218,
    SESSIONS_MSG_HEARD = 219,

    SESSIONS_MSG_READ_OPEN = 300,
    SESSIONS_MSG_READ = 301,
    SESSIONS_MSG_READ_DONE = 302,
    SESSIONS_MSG_WRITE_OPEN = 303,
    SESSIONS_MSG_WRITE = 304,
    SESSIONS_MSG_WRITE_READY = 305,
    SESSIONS_MSG_WRITE_CLOSE = 306,
    SESSIONS_MSG_READ_CANCEL = 307,

    // A client's terminal bytes, both ways, and its resize: on every OS the terminal rides the
    // client's own connection. The numbers are the C build's MSG_WIN32_TTY_*.
    SESSIONS_MSG_TTY_INPUT = 400,
    SESSIONS_MSG_TTY_OUTPUT = 401,
    SESSIONS_MSG_TTY_RESIZE = 402,

    // The world's language (the language's wire).
    SESSIONS_MSG_LANGUAGE_REQUEST = 500,
    SESSIONS_MSG_LANGUAGE_ANSWER = 501,
    SESSIONS_MSG_LANGUAGE_EVENT = 502,
    SESSIONS_MSG_WINDOW = 503,
};

// The header's size (IMSG_HEADER_SIZE).
#define SESSIONS_PROTO_HEADER 16u
// The largest frame either side sends, header included (the language's MAX_FRAME).
#define SESSIONS_PROTO_MAX_FRAME ((size_t)64u << 20u)
// The largest payload (PROC_MAX_MESSAGE).
#define SESSIONS_PROTO_MAX_PAYLOAD (SESSIONS_PROTO_MAX_FRAME - SESSIONS_PROTO_HEADER)
// The largest payload a file's data is cut to (MAX_IMSGSIZE - IMSG_HEADER_SIZE): imsg's own
// default, which file.c chunks by whatever the peer's maximum.
#define SESSIONS_PROTO_MAX_IMSGSIZE 16384u
// The C's O_APPEND as write-open carries it; only its meaning crosses, both sides agree.
#define SESSIONS_PROTO_O_APPEND 0x0008

// One frame (imsg_compose), appended to out: pid is the sender's.
void sessions_proto_encode(uint32_t kind, uint32_t pid, str payload, struct buf *out);

// Reassembles frames from bytes as they arrive, in any pieces (imsgbuf_read, imsg_get).
struct sessions_proto_decoder {
    struct buf held;
    // Bytes of held already taken as frames.
    size_t taken;
};
void sessions_proto_decoder_init(struct sessions_proto_decoder *d, struct allocator *a);
void sessions_proto_decoder_drop(struct sessions_proto_decoder *d);
void sessions_proto_decoder_push(struct sessions_proto_decoder *d, str bytes);
// Whether part of a frame has come and not its rest (msgbuf_read_pending).
bool sessions_proto_decoder_pending(const struct sessions_proto_decoder *d);
enum sessions_proto_next : uint8_t {
    sessions_proto_frame,   // *kind and *payload are the next frame's
    sessions_proto_partial, // its rest hasn't come
    sessions_proto_bad,     // a length no frame can have, said in err: bad from here on
};
// The next whole frame: its payload is a view of the decoder's, until it is next pushed to.
enum sessions_proto_next sessions_proto_decoder_next(struct sessions_proto_decoder *d, uint32_t *kind, str *payload,
                                                     struct error *err);

// A NUL-terminated string payload, as identify, detach, lock and shell send them: false for an
// empty payload or one not ending in NUL (the C's "bad ... string"); *out is it without the NUL.
bool sessions_proto_c_string(str data, str *out);
// A string as a NUL-terminated payload, appended to out.
void sessions_proto_put_c_string(struct buf *out, str s);
void sessions_proto_put_i32(struct buf *out, int32_t v);
void sessions_proto_put_u32(struct buf *out, uint32_t v);
bool sessions_proto_get_i32(str data, int32_t *out);
bool sessions_proto_get_u64(str data, uint64_t *out);
// struct msg_resize_data: the client's terminal size.
void sessions_proto_resize_data(uint32_t sx, uint32_t sy, struct buf *out);
bool sessions_proto_get_resize(str data, uint32_t *sx, uint32_t *sy);
// MSG_EXIT's payload: the exit value, then the message with its NUL when there is one.
void sessions_proto_exit_data(int32_t retval, const str *message, struct buf *out);

// struct msg_read_open / msg_write_open: a stream, a descriptor number the client opens (0, 1 or
// 2) or -1 for the path, write flags (write-open only: O_APPEND when appending), then the path.
struct sessions_proto_file_open {
    int32_t stream;
    int32_t fd;
    bool has_flags;
    int32_t flags;
    struct buf path;
};
void sessions_proto_file_open_encode(const struct sessions_proto_file_open *f, struct buf *out);
// write says which of the two it is (msg_write_open has flags); an empty path reads as "-". The
// caller has initialised f->path.
bool sessions_proto_file_open_decode(str data, bool write, struct sessions_proto_file_open *f);
// msg_read_data / msg_write_data: a stream, then bytes.
void sessions_proto_stream_data(int32_t stream, str bytes, struct buf *out);
// msg_read_done / msg_write_ready: a stream and an error number (0 for none).
void sessions_proto_stream_error(int32_t stream, int32_t error, struct buf *out);
bool sessions_proto_get_stream_error(str data, int32_t *stream, int32_t *error);

// A connection's frames (proc.c's tmuxpeer): what came in reassembled into frames, what goes out
// framed, and the mark that ends it once what was queued has gone.
struct sessions_peer {
    struct platform_connection *conn;
    struct sessions_proto_decoder decoder;
    // PEER_BAD: it is ending; nothing more is sent, and it goes once flushed.
    bool bad;
};
// The peer takes conn.
void sessions_peer_init(struct sessions_peer *p, struct platform_connection *conn, struct allocator *a);
// Sends one frame (proc_send); false once the peer is bad or the write failed.
bool sessions_peer_send(struct sessions_peer *p, uint32_t kind, str payload);
// Ends it once what was sent has gone (proc_kill_peer).
void sessions_peer_kill(struct sessions_peer *p);
// Closes the connection (proc_remove_peer); it stays until sessions_peer_drop.
void sessions_peer_close(struct sessions_peer *p);
// Frees the connection and the decoder.
void sessions_peer_drop(struct sessions_peer *p);

#endif
