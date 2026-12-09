// Who may connect (server-acl.c): users by number, each with write access or read-only. The
// server's own user and root are allowed from the start. sessions_server_peer_uid is server.h's.
#ifndef SESSIONS_ACL_H
#define SESSIONS_ACL_H

#include "base.h"

#include "platform/file.h"

struct sessions_core;

// Root and the server's own user are allowed (server_acl_init).
void sessions_acl_init(struct sessions_core *core);
// The users allowed, as access lists them (server_acl_display): "name (R)" or "name (W)", pushed
// to out.
void sessions_acl_display(const struct sessions_core *core, struct platform_buf_list *out);
void sessions_acl_allow(struct sessions_core *core, uint32_t uid);
void sessions_acl_deny(struct sessions_core *core, uint32_t uid);
// Gives a user write access, and its clients with it (server_acl_user_allow_write).
void sessions_acl_allow_write(struct sessions_core *core, uint32_t uid);
// Makes a user read-only, and its clients with it (server_acl_user_deny_write).
void sessions_acl_deny_write(struct sessions_core *core, uint32_t uid);
// Whether a client's user is allowed, made read-only if its user is (server_acl_join).
bool sessions_acl_join(struct sessions_core *core, uint32_t client);

#endif
