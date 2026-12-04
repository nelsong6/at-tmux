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
 * ordos/format-fields.h: sessions' own format variables, sorted by name
 * (interfaces.md 5.1a, 3). FORMAT_FIELDS(X) calls X(name, type, TYPE) for each:
 * name is the variable (format.c's format_cb_<name>), type its value's kind in
 * lower and upper case (text, number, flag, time, pane, window, session).
 * format.c builds its table from this list, so a variable without its callback,
 * or with a callback of another type, does not compile. The language's Field
 * list is the view of these a tool gets: requests checks it against this list
 * when building (requests/fields.c). It includes nothing.
 */

#ifndef ORDOS_FORMAT_FIELDS_H
#define ORDOS_FORMAT_FIELDS_H

#define FORMAT_FIELDS(X) \
	X(active_window_index, number, NUMBER) \
	X(alternate_on, flag, FLAG) \
	X(alternate_saved_x, number, NUMBER) \
	X(alternate_saved_y, number, NUMBER) \
	X(at_protocol_version, text, TEXT) \
	X(buffer_created, time, TIME) \
	X(buffer_full, text, TEXT) \
	X(buffer_mode_format, text, TEXT) \
	X(buffer_name, text, TEXT) \
	X(buffer_sample, text, TEXT) \
	X(buffer_size, number, NUMBER) \
	X(client_activity, time, TIME) \
	X(client_cell_height, number, NUMBER) \
	X(client_cell_width, number, NUMBER) \
	X(client_control_mode, flag, FLAG) \
	X(client_created, time, TIME) \
	X(client_discarded, number, NUMBER) \
	X(client_flags, text, TEXT) \
	X(client_height, number, NUMBER) \
	X(client_key_table, text, TEXT) \
	X(client_last_session, text, TEXT) \
	X(client_mode_format, text, TEXT) \
	X(client_name, text, TEXT) \
	X(client_pid, number, NUMBER) \
	X(client_prefix, flag, FLAG) \
	X(client_readonly, flag, FLAG) \
	X(client_session, text, TEXT) \
	X(client_termfeatures, text, TEXT) \
	X(client_termname, text, TEXT) \
	X(client_termtype, text, TEXT) \
	X(client_theme, text, TEXT) \
	X(client_tty, text, TEXT) \
	X(client_uid, number, NUMBER) \
	X(client_user, text, TEXT) \
	X(client_utf8, flag, FLAG) \
	X(client_width, number, NUMBER) \
	X(client_written, number, NUMBER) \
	X(config_files, text, TEXT) \
	X(cursor_blinking, flag, FLAG) \
	X(cursor_character, text, TEXT) \
	X(cursor_colour, text, TEXT) \
	X(cursor_flag, flag, FLAG) \
	X(cursor_shape, text, TEXT) \
	X(cursor_very_visible, flag, FLAG) \
	X(cursor_x, number, NUMBER) \
	X(cursor_y, number, NUMBER) \
	X(history_all_bytes, text, TEXT) \
	X(history_bytes, number, NUMBER) \
	X(history_limit, number, NUMBER) \
	X(history_size, number, NUMBER) \
	X(host, text, TEXT) \
	X(host_short, text, TEXT) \
	X(insert_flag, flag, FLAG) \
	X(keypad_cursor_flag, flag, FLAG) \
	X(keypad_flag, flag, FLAG) \
	X(last_window_index, number, NUMBER) \
	X(loop_last_flag, flag, FLAG) \
	X(mouse_all_flag, flag, FLAG) \
	X(mouse_any_flag, flag, FLAG) \
	X(mouse_button_flag, flag, FLAG) \
	X(mouse_hyperlink, text, TEXT) \
	X(mouse_line, text, TEXT) \
	X(mouse_pane, pane, PANE) \
	X(mouse_sgr_flag, flag, FLAG) \
	X(mouse_standard_flag, flag, FLAG) \
	X(mouse_status_line, number, NUMBER) \
	X(mouse_status_range, text, TEXT) \
	X(mouse_utf8_flag, flag, FLAG) \
	X(mouse_word, text, TEXT) \
	X(mouse_x, number, NUMBER) \
	X(mouse_y, number, NUMBER) \
	X(next_session_id, session, SESSION) \
	X(origin_flag, flag, FLAG) \
	X(pane_active, flag, FLAG) \
	X(pane_at_bottom, flag, FLAG) \
	X(pane_at_left, flag, FLAG) \
	X(pane_at_right, flag, FLAG) \
	X(pane_at_top, flag, FLAG) \
	X(pane_bg, text, TEXT) \
	X(pane_bottom, number, NUMBER) \
	X(pane_closing, flag, FLAG) \
	X(pane_current_command, text, TEXT) \
	X(pane_current_path, text, TEXT) \
	X(pane_dead, flag, FLAG) \
	X(pane_dead_signal, text, TEXT) \
	X(pane_dead_status, number, NUMBER) \
	X(pane_dead_time, time, TIME) \
	X(pane_fg, text, TEXT) \
	X(pane_format, flag, FLAG) \
	X(pane_height, number, NUMBER) \
	X(pane_id, pane, PANE) \
	X(pane_in_mode, number, NUMBER) \
	X(pane_index, number, NUMBER) \
	X(pane_input_off, flag, FLAG) \
	X(pane_key_mode, text, TEXT) \
	X(pane_last, flag, FLAG) \
	X(pane_left, number, NUMBER) \
	X(pane_marked, flag, FLAG) \
	X(pane_marked_set, flag, FLAG) \
	X(pane_mode, text, TEXT) \
	X(pane_path, text, TEXT) \
	X(pane_pid, number, NUMBER) \
	X(pane_pipe, flag, FLAG) \
	X(pane_right, number, NUMBER) \
	X(pane_search_string, text, TEXT) \
	X(pane_start_command, text, TEXT) \
	X(pane_start_path, text, TEXT) \
	X(pane_synchronized, flag, FLAG) \
	X(pane_tabs, text, TEXT) \
	X(pane_title, text, TEXT) \
	X(pane_top, number, NUMBER) \
	X(pane_tty, text, TEXT) \
	X(pane_unseen_changes, flag, FLAG) \
	X(pane_width, number, NUMBER) \
	X(pid, number, NUMBER) \
	X(scroll_region_lower, number, NUMBER) \
	X(scroll_region_upper, number, NUMBER) \
	X(server_restore, text, TEXT) \
	X(server_sessions, number, NUMBER) \
	X(server_upgrade, text, TEXT) \
	X(session_active, flag, FLAG) \
	X(session_activity, time, TIME) \
	X(session_activity_flag, flag, FLAG) \
	X(session_alert, text, TEXT) \
	X(session_alerts, text, TEXT) \
	X(session_attached, number, NUMBER) \
	X(session_attached_list, text, TEXT) \
	X(session_bell_flag, flag, FLAG) \
	X(session_created, time, TIME) \
	X(session_format, flag, FLAG) \
	X(session_group, text, TEXT) \
	X(session_group_attached, number, NUMBER) \
	X(session_group_attached_list, text, TEXT) \
	X(session_group_list, text, TEXT) \
	X(session_group_many_attached, flag, FLAG) \
	X(session_group_size, number, NUMBER) \
	X(session_grouped, flag, FLAG) \
	X(session_hidden, flag, FLAG) \
	X(session_id, session, SESSION) \
	X(session_last_attached, time, TIME) \
	X(session_many_attached, flag, FLAG) \
	X(session_marked, flag, FLAG) \
	X(session_name, text, TEXT) \
	X(session_path, text, TEXT) \
	X(session_silence_flag, flag, FLAG) \
	X(session_stack, text, TEXT) \
	X(session_windows, number, NUMBER) \
	X(sixel_support, flag, FLAG) \
	X(socket_path, text, TEXT) \
	X(start_time, time, TIME) \
	X(synchronized_output_flag, flag, FLAG) \
	X(tree_mode_format, text, TEXT) \
	X(uid, number, NUMBER) \
	X(user, text, TEXT) \
	X(version, text, TEXT) \
	X(window_active, flag, FLAG) \
	X(window_active_clients, number, NUMBER) \
	X(window_active_clients_list, text, TEXT) \
	X(window_active_sessions, number, NUMBER) \
	X(window_active_sessions_list, text, TEXT) \
	X(window_activity, time, TIME) \
	X(window_activity_flag, flag, FLAG) \
	X(window_bell_flag, flag, FLAG) \
	X(window_bigger, flag, FLAG) \
	X(window_cell_height, number, NUMBER) \
	X(window_cell_width, number, NUMBER) \
	X(window_closing, flag, FLAG) \
	X(window_end_flag, flag, FLAG) \
	X(window_flags, text, TEXT) \
	X(window_format, flag, FLAG) \
	X(window_height, number, NUMBER) \
	X(window_id, window, WINDOW) \
	X(window_index, number, NUMBER) \
	X(window_last_flag, flag, FLAG) \
	X(window_layout, text, TEXT) \
	X(window_linked, flag, FLAG) \
	X(window_linked_sessions, number, NUMBER) \
	X(window_linked_sessions_list, text, TEXT) \
	X(window_marked_flag, flag, FLAG) \
	X(window_name, text, TEXT) \
	X(window_offset_x, number, NUMBER) \
	X(window_offset_y, number, NUMBER) \
	X(window_panes, number, NUMBER) \
	X(window_raw_flags, text, TEXT) \
	X(window_silence_flag, flag, FLAG) \
	X(window_stack_index, number, NUMBER) \
	X(window_start_flag, flag, FLAG) \
	X(window_visible_layout, text, TEXT) \
	X(window_width, number, NUMBER) \
	X(window_zoomed_flag, flag, FLAG) \
	X(world_file, text, TEXT) \
	X(wrap_flag, flag, FLAG)

#endif /* ORDOS_FORMAT_FIELDS_H */
