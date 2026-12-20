// The session set's save, generated as every app's is (kb c-world-app-save-in-the-language): its declaration
// embedded and read by the language's generator (ix/language's lang_gen_save), into out/gen/.../save/.
#include "language/generate.h"

static const unsigned char save_proto[] = {
#embed "save/save.proto"
};

int main(int argc, char **argv) {
    static const struct lang_gen_source files[] = {{"save.proto", save_proto, sizeof save_proto}};
    return lang_gen_save(argc, argv, files, 1, "sessions", "sessions_save_");
}
