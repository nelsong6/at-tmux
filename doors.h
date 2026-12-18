// ix/sessions' doors (kb ix-doors-declared-in-c-generated-at-build; ix/decl's decl_doors.h): what reaches the world
// from outside its process. The build makes the only code that opens them (<sessions_doors.h>), and ix.exe says
// them in its record. A move's new build serves the pipes the old one opened (platform_listener_import).
#define SESSIONS_DOORS(IN, OUT, KEEPS)                                                                             \
    IN(pipes, world, 0, DECL_DOOR_BY_SAME_USER,                                                                    \
       "this PC's user's ix commands and tools, each proving itself with the nonce the pipe gave it",              \
       "the world's pipes (on Unix its socket), named for the user and the world, where a client reaches the "     \
       "world's server")
