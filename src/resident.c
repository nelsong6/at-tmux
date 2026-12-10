// Residents' menus: the provider's registration and what a resident answers (resident.h). A
// popup's keys and a menu's cells cross as any typed program's do (typed.c).
#include "sessions/resident.h"

#include "sessions/core.h"
#include "sessions/job.h"
#include "sessions/registry.h"
#include "sessions/server.h"

void sessions_popup_provider_register(struct sessions_core *core, struct sessions_popup_provider *provider) {
    core->registry->popup_provider = provider;
}

void sessions_resident_answer(struct sessions_core *core, struct lang_from_resident *from) {
    const struct lang_menu_draw *draw = lang_from_resident_get_draw(from);
    if (draw != nullptr && draw->draw != nullptr) {
        sessions_job_resident_draw(core, draw->menu, draw->draw);
    }
    struct lang_menu_exit *exit = lang_take(&lang_from_resident_desc, from, lang_from_resident_is_exit);
    if (exit != nullptr) {
        sessions_job_resident_exited(core, exit->menu, exit);
    }
    lang_free(core->a, &lang_from_resident_desc, from);
}

void sessions_resident_lost(struct sessions_core *core, uint32_t menu, str text) {
    struct allocator *a = core->a;
    struct lang_draw *draw = lang_new(a, &lang_draw_desc);
    uint32_t row = 0;
    while (text.len > 0) {
        size_t nl = str_find(text, STR("\n"));
        str line = str_slice(text, 0, nl);
        if (line.len > 0 && line.ptr[line.len - 1] == '\r') {
            line.len--;
        }
        struct lang_run *run = lang_new(a, &lang_run_desc);
        run->row = row++;
        // A cell a character: its first byte and those that continue it.
        for (size_t i = 0; i < line.len;) {
            size_t n = 1;
            while (i + n < line.len && ((uint8_t)line.ptr[i + n] & 0xc0U) == 0x80U) {
                n++;
            }
            struct lang_cell *c = lang_list_push(a, &lang_cell_desc, &run->cells);
            c->text = lang_str_copy(a, str_slice(line, i, n));
            c->width = 1;
            i += n;
        }
        lang_draw_op_set_run(lang_list_push(a, &lang_draw_op_desc, &draw->ops), run);
        text = nl < text.len ? str_slice(text, nl + 1, text.len - nl - 1) : STR("");
    }
    sessions_job_resident_draw(core, menu, draw);
    lang_free(a, &lang_draw_desc, draw);
    struct lang_menu_exit *exit = lang_new(a, &lang_menu_exit_desc);
    exit->menu = menu;
    exit->code = 1;
    sessions_job_resident_exited(core, menu, exit);
}

