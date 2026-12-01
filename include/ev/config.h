#pragma once
#ifndef CONFIG_H98BA56D25D28991FE5FB1F3FE240D0E1
#define CONFIG_H98BA56D25D28991FE5FB1F3FE240D0E1

#include "ev/common.h"

#include <cstdint>
#include <utility>

namespace ev::core {

constexpr wchar_t kConfigSection[] = L"Everything";
constexpr wchar_t kConfigFile[] = L"Everything.ini";
constexpr wchar_t kConfigFileTemp[] = L"Everything.ini.tmp";

wstring InstanceSuffixedName(const wstring& base, const wstring& instance);

struct IniEntry {
	wstring key;
	wstring value;
};

struct IniSection {
	wstring name;
	vector<IniEntry> entries;

	const wstring* Find(wstring_view key) const;
	wstring* FindMutable(wstring_view key);
	void Set(wstring_view key, wstring_view value);
	bool Remove(wstring_view key);
};

enum class IniEncoding {
	kAnsi = 0,
	kUtf8 = 1,
	kUtf8Bom = 2,
	kUtf16Le = 3,
};

class IniFile {
	public:
	IniFile() = default;

	void Clear();

	bool LoadFromFile(const wstring& path, bool* missing = nullptr);

	bool LoadFromText(wstring_view text);

	bool SaveToFile(const wstring& path) const;

	IniEncoding Encoding() const { return m_Encoding; }

	IniSection& GetOrAddSection(wstring_view name);
	const IniSection* FindSection(wstring_view name) const;

	bool HasKey(wstring_view section, wstring_view key) const;
	wstring GetString(wstring_view section, wstring_view key, wstring_view def) const;

	bool GetBool(wstring_view section, wstring_view key, bool def) const;
	int GetInt(wstring_view section, wstring_view key, int def) const;
	uint32_t GetUInt(wstring_view section, wstring_view key, uint32_t def) const;
	int8_t GetChar(wstring_view section, wstring_view key, int8_t def) const;
	uint32_t GetHex(wstring_view section, wstring_view key, uint32_t def) const;

	void SetString(wstring_view section, wstring_view key, wstring_view value);
	void SetBool(wstring_view section, wstring_view key, bool value);
	void SetInt(wstring_view section, wstring_view key, int value);

	static bool DecodeToText(const std::string& raw, wstring* out, IniEncoding* enc);
	static std::string EncodeFromText(wstring_view text, IniEncoding enc);

	static IniEncoding DefaultSaveEncoding() { return IniEncoding::kAnsi; }

	private:
	vector<IniSection> m_vecSections;
	wstring m_wstrSourcePath;
	IniEncoding m_Encoding = IniEncoding::kUtf8;
};

#define EV_CONFIG_KEYS(X)                                                                          \
                                                                                                   \
	X(INT, window_x, 0)                                                                            \
	X(INT, window_y, 0)                                                                            \
	X(INT, window_wide, 0)                                                                         \
	X(INT, window_high, 0)                                                                         \
	X(CHAR, maximized, 0)                                                                          \
	X(CHAR, minimized, 0)                                                                          \
	X(CHAR, fullscreen, 0)                                                                         \
	X(CHAR, ontop, 0)                                                                              \
	X(CHAR, bring_into_view, 1)                                                                    \
	X(INT, alpha, 255)                                                                             \
	X(CHAR, match_whole_word, 0)                                                                   \
	X(CHAR, match_path, 0)                                                                         \
	X(CHAR, match_case, 0)                                                                         \
	X(CHAR, match_diacritics, 0)                                                                   \
	X(CHAR, match_regex, 0)                                                                        \
	X(CHAR, view, 0)                                                                               \
	X(INT, thumbnail_size, 64)                                                                     \
	X(CHAR, thumbnail_fill, 0)                                                                     \
	X(INT, min_thumbnail_size, 32)                                                                 \
	X(INT, max_thumbnail_size, 256)                                                                \
	X(INT, medium_thumbnail_size, 64)                                                              \
	X(INT, large_thumbnail_size, 128)                                                              \
	X(INT, extra_large_thumbnail_size, 256)                                                        \
	X(INT, thumbnail_load_size, 0)                                                                 \
	X(CHAR, thumbnail_overlay_icon, 1)                                                             \
	X(CHAR, shell_max_path, 0)                                                                     \
	X(CHAR, allow_multiple_windows, 0)                                                             \
	X(CHAR, allow_multiple_instances, 0)                                                           \
	X(CHAR, run_in_background, 1)                                                                  \
	X(CHAR, show_in_taskbar, 1)                                                                    \
	X(CHAR, show_tray_icon, 1)                                                                     \
	X(CHAR, minimize_to_tray, 0)                                                                   \
	X(CHAR, toggle_window_from_tray_icon, 0)                                                       \
	X(CHAR, alternate_row_color, 0)                                                                \
	X(CHAR, show_mouseover, 0)                                                                     \
	X(CHAR, check_for_updates_on_startup, 0)                                                       \
	X(CHAR, beta_updates, 0)                                                                       \
	X(CHAR, show_highlighted_search_terms, 1)                                                      \
	X(INT, text_size, 0)                                                                           \
	X(CHAR, hide_empty_search_results, 0)                                                          \
	X(CHAR, clear_selection_on_search, 1)                                                          \
	X(CHAR, show_focus_on_search, 0)                                                               \
	X(INT, new_window_key, 0)                                                                      \
	X(INT, show_window_key, 0)                                                                     \
	X(INT, toggle_window_key, 0)                                                                   \
	X(INT, language, 0)                                                                            \
	X(CHAR, show_selected_item_in_statusbar, 1)                                                    \
	X(STRING, statusbar_selected_item_format, L"")                                                 \
	X(CHAR, show_size_in_statusbar, 0)                                                             \
	X(CHAR, statusbar_size_format, 0)                                                              \
	X(STRING, open_folder_command2, L"")                                                           \
	X(STRING, open_file_command2, L"")                                                             \
	X(STRING, open_path_command2, L"")                                                             \
	X(STRING, explore_command2, L"")                                                               \
	X(STRING, explore_path_command2, L"")                                                          \
	X(STRING, window_title_format, L"")                                                            \
	X(STRING, taskbar_notification_title_format, L"")                                              \
	X(STRING, instance_name, L"")                                                                  \
	X(INT, translucent_selection_rectangle_alpha, 70)                                              \
	X(INT, min_zoom, -6)                                                                           \
	X(INT, max_zoom, 27)                                                                           \
	X(CHAR, context_menu_type, 0)                                                                  \
	X(CHAR, context_menu_shell_extensions, 1)                                                      \
	X(CHAR, auto_include_fixed_volumes, 1)                                                         \
	X(CHAR, auto_include_removable_volumes, 0)                                                     \
	X(CHAR, auto_remove_offline_ntfs_volumes, 1)                                                   \
	X(CHAR, auto_remove_moved_ntfs_volumes, 1)                                                     \
	X(CHAR, auto_include_fixed_refs_volumes, 1)                                                    \
	X(CHAR, auto_include_removable_refs_volumes, 0)                                                \
	X(CHAR, auto_remove_offline_refs_volumes, 1)                                                   \
	X(CHAR, auto_remove_moved_refs_volumes, 1)                                                     \
	X(CHAR, find_mount_points_on_removable_volumes, 0)                                             \
	X(CHAR, scan_volume_drive_letters, 1)                                                          \
	X(CHAR, last_export_type, 0)                                                                   \
	X(INT, max_threads, 0)                                                                         \
	X(CHAR, reuse_threads, 1)                                                                      \
	X(INT, find_subfolders_and_files_max_threads, 0)                                               \
	X(CHAR, single_parent_context_menu, 0)                                                         \
	X(INT, auto_size_1, 512)                                                                       \
	X(INT, auto_size_2, 640)                                                                       \
	X(INT, auto_size_3, 768)                                                                       \
	X(INT, auto_size_aspect_ratio_x, 9)                                                            \
	X(INT, auto_size_aspect_ratio_y, 7)                                                            \
	X(CHAR, auto_size_width_only, 0)                                                               \
	X(INT, auto_size_path_x, 1)                                                                    \
	X(INT, auto_size_path_y, 2)                                                                    \
	X(CHAR, sticky_vscroll_bottom, 1)                                                              \
	X(CHAR, last_options_page, 0)                                                                  \
	X(CHAR, draw_focus_rect, 1)                                                                    \
	X(STRING, date_format, L"")                                                                    \
	X(STRING, time_format, L"")                                                                    \
	X(INT, listview_item_high, 0)                                                                  \
	X(CHAR, single_click_open, 0)                                                                  \
	X(CHAR, underline_icon_titles, 0)                                                              \
	X(CHAR, icons_only, 0)                                                                         \
	X(CHAR, icon_shell_extensions, 1)                                                              \
	X(INT, auto_scroll_repeat_delay, 250)                                                          \
	X(INT, auto_scroll_repeat_rate, 50)                                                            \
	X(INT, open_many_files_warning_threshold, 16)                                                  \
	X(CHAR, set_foreground_window_attach_thread_input, 0)                                          \
	X(CHAR, debug, 0)                                                                              \
	X(CHAR, debug_log, 0)                                                                          \
	X(CHAR, verbose, 0)                                                                            \
	X(CHAR, lvm, 1)                                                                                \
	X(CHAR, ipc, 1)                                                                                \
	X(CHAR, home_match_case, 0)                                                                    \
	X(CHAR, home_match_whole_word, 0)                                                              \
	X(CHAR, home_match_path, 0)                                                                    \
	X(CHAR, home_match_diacritics, 0)                                                              \
	X(CHAR, home_regex, 0)                                                                         \
	X(CHAR, home_search, 1)                                                                        \
	X(CHAR, home_filter, 0)                                                                        \
	X(CHAR, home_sort, 0)                                                                          \
	X(CHAR, home_view, 0)                                                                          \
	X(CHAR, home_index, 1)                                                                         \
	X(CHAR, allow_multiple_windows_from_tray, 0)                                                   \
	X(CHAR, single_click_tray, 0)                                                                  \
	X(CHAR, close_on_execute, 0)                                                                   \
	X(CHAR, double_click_path, 0)                                                                  \
	X(CHAR, update_display_after_scroll, 0)                                                        \
	X(CHAR, update_display_after_mask, 1)                                                          \
	X(CHAR, auto_scroll_view, 0)                                                                   \
	X(CHAR, double_quote_copy_as_path, 0)                                                          \
	X(CHAR, snap, 0)                                                                               \
	X(INT, snaplen, 10)                                                                            \
	X(CHAR, rename_select_filepart_only, 0)                                                        \
	X(CHAR, rename_move_caret_to_selection_end, 0)                                                 \
	X(CHAR, rename_nav, 0)                                                                         \
	X(CHAR, search_edit_move_caret_to_selection_end, 0)                                            \
	X(CHAR, search_edit_drag_accept_files, 0)                                                      \
	X(CHAR, select_search_on_mouse_click, 1)                                                       \
	X(CHAR, focus_search_on_activate, 0)                                                           \
	X(CHAR, reset_vscroll_on_search, 1)                                                            \
	X(CHAR, wrap_focus, 0)                                                                         \
	X(CHAR, load_icon_priority, 0)                                                                 \
	X(CHAR, load_thumbnail_priority, 0)                                                            \
	X(CHAR, load_fileinfo_priority, 0)                                                             \
	X(CHAR, always_request_all_fileinfo, 0)                                                        \
	X(INT, header_high, 0)                                                                         \
	X(CHAR, hide_on_close, 0)                                                                      \
	X(INT, max_hidden_windows, 0)                                                                  \
	X(CHAR, winmm, 0)                                                                              \
	X(CHAR, menu_escape_amp, 1)                                                                    \
	X(CHAR, menu_folders, 0)                                                                       \
	X(STRING, menu_folder_separator, L"")                                                          \
	X(INT, menu_items_per_column, 0)                                                               \
	X(CHAR, new_inherit, 1)                                                                        \
	X(CHAR, full_row_select, 0)                                                                    \
	X(STRING, tray_show_command_line, L"")                                                         \
	X(INT, dpi, 96)                                                                                \
	X(CHAR, ctrl_mouse_wheel_action, 1)                                                            \
	X(CHAR, lvm_scroll, 1)                                                                         \
	X(CHAR, allow_open, 1)                                                                         \
	X(CHAR, allow_context_menu, 1)                                                                 \
	X(CHAR, allow_delete, 1)                                                                       \
	X(CHAR, allow_rename, 1)                                                                       \
	X(CHAR, allow_cut, 1)                                                                          \
	X(CHAR, allow_copy, 1)                                                                         \
	X(CHAR, allow_paste, 1)                                                                        \
	X(CHAR, allow_drag_drop, 1)                                                                    \
	X(CHAR, allow_window_message_filter_dragdrop, 0)                                               \
	X(CHAR, auto_column_widths, 0)                                                                 \
	X(CHAR, hotkey_explorer_path_search, 0)                                                        \
	X(CHAR, hotkey_user_notification_state, 0)                                                     \
	X(CHAR, get_key_name_text, 1)                                                                  \
	X(CHAR, paste_new_line_op, 0)                                                                  \
	X(CHAR, esc_cancel_action, 1)                                                                  \
	X(CHAR, fast_ascii_search, 1)                                                                  \
	X(CHAR, match_path_when_search_contains_path_separator, 1)                                     \
	X(CHAR, allow_literal_operators, 0)                                                            \
	X(CHAR, allow_round_bracket_parenthesis, 0)                                                    \
	X(CHAR, expand_environment_variables, 0)                                                       \
	X(CHAR, search_as_you_type, 1)                                                                 \
	X(CHAR, always_update_query_on_search_parameter_change, 0)                                     \
	X(CHAR, convert_forward_slash_to_backslash, 0)                                                 \
	X(CHAR, match_whole_filename_when_using_wildcards, 1)                                          \
	X(CHAR, operator_precedence, 0)                                                                \
	X(CHAR, replace_exact_trailing_star_dot_star_with_star, 1)                                     \
	X(CHAR, allow_exclamation_point_not, 1)                                                        \
	X(STRING, search_command_prefix, L"")                                                          \
	X(CHAR, auto_complete_search_command, 1)                                                       \
	X(CHAR, double_buffer, 1)                                                                      \
	X(STRING, search, L"")                                                                         \
	X(CHAR, show_number_of_results_with_selection, 0)                                              \
	X(CHAR, date_descending_first, 0)                                                              \
	X(CHAR, size_descending_first, 0)                                                              \
	X(CHAR, size_format, 2)                                                                        \
	X(CHAR, alpha_select, 0)                                                                       \
	X(CHAR, tooltips, 1)                                                                           \
	X(CHAR, listview_tooltips, 1)                                                                  \
	X(CHAR, show_detailed_listview_tooltips, 1)                                                    \
	X(CHAR, rtl_listview_edit, 0)                                                                  \
	X(CHAR, force_path_ltr_order, 1)                                                               \
	X(CHAR, force_path_left_align, 1)                                                              \
	X(CHAR, date_time_order, 0)                                                                    \
	X(CHAR, date_time_align, 1)                                                                    \
	X(CHAR, size_align, 3)                                                                         \
	X(CHAR, invert_layout, 0)                                                                      \
	X(CHAR, update_layout_on_input_language_change, 0)                                             \
	X(CHAR, control_shift_action, 3)                                                               \
	X(CHAR, change_search_rtl_reading_action, 3)                                                   \
	X(CHAR, invert_layout_action, 3)                                                               \
	X(CHAR, bookmark_remember_case, 1)                                                             \
	X(CHAR, bookmark_remember_wholeword, 1)                                                        \
	X(CHAR, bookmark_remember_path, 1)                                                             \
	X(CHAR, bookmark_remember_diacritic, 1)                                                        \
	X(CHAR, bookmark_remember_regex, 1)                                                            \
	X(CHAR, bookmark_remember_sort, 1)                                                             \
	X(INT, bookmark_remember_view, 1)                                                              \
	X(CHAR, bookmark_remember_filter, 1)                                                           \
	X(CHAR, bookmark_remember_index, 1)                                                            \
	X(CHAR, bookmark_remember_search, 1)                                                           \
	X(INT, bookmark_organize_x, 0)                                                                 \
	X(INT, bookmark_organize_y, 0)                                                                 \
	X(INT, bookmark_organize_wide, 0)                                                              \
	X(INT, bookmark_organize_high, 0)                                                              \
	X(CHAR, exclude_list_enabled, 1)                                                               \
	X(CHAR, exclude_hidden_files_and_folders, 0)                                                   \
	X(CHAR, exclude_system_files_and_folders, 0)                                                   \
	X(STRING, include_only_files, L"")                                                             \
	X(STRING, exclude_files, L"")                                                                  \
	X(STRING, db_location, L"")                                                                    \
	X(CHAR, db_multi_user_filename, 0)                                                             \
	X(CHAR, db_compress, 0)                                                                        \
	X(CHAR, index_size, 1)                                                                         \
	X(CHAR, fast_size_sort, 1)                                                                     \
	X(CHAR, index_date_created, 0)                                                                 \
	X(CHAR, fast_date_created_sort, 0)                                                             \
	X(CHAR, index_date_modified, 1)                                                                \
	X(CHAR, fast_date_modified_sort, 1)                                                            \
	X(CHAR, index_date_accessed, 0)                                                                \
	X(CHAR, fast_date_accessed_sort, 0)                                                            \
	X(CHAR, index_attributes, 0)                                                                   \
	X(CHAR, fast_attributes_sort, 0)                                                               \
	X(CHAR, index_folder_size, 0)                                                                  \
	X(CHAR, fast_path_sort, 1)                                                                     \
	X(CHAR, fast_extension_sort, 0)                                                                \
	X(CHAR, extended_information_cache_monitor, 1)                                                 \
	X(CHAR, db_update_thread_priority, -15)                                                        \
	X(CHAR, index_recent_changes, 1)                                                               \
	X(INT, refs_file_id_extd_directory_info_buffer_size, 0)                                        \
	X(CHAR, folder_update_thread_mode_background, 0)                                               \
	X(CHAR, folder_update_rescan_asap, 1)                                                          \
	X(CHAR, monitor_thread_mode_background, 1)                                                     \
	X(INT, monitor_retry_delay, 30000)                                                             \
	X(INT, monitor_update_delay, 1000)                                                             \
	X(CHAR, monitor_pause, 0)                                                                      \
	X(HEX, usn_record_filter, 4294967295)                                                          \
	X(HEX, cancel_delay, 1000)                                                                     \
	X(CHAR, allow_ntfs_open_file_by_id, 1)                                                         \
	X(CHAR, always_update_folder_recent_change, 0)                                                 \
	X(INT, editor_x, 0)                                                                            \
	X(INT, editor_y, 0)                                                                            \
	X(INT, editor_wide, 0)                                                                         \
	X(INT, editor_high, 0)                                                                         \
	X(CHAR, editor_maximized, 0)                                                                   \
	X(CHAR, file_list_relative_paths, 0)                                                           \
	X(INT, rename_x, 0)                                                                            \
	X(INT, rename_y, 0)                                                                            \
	X(INT, rename_wide, 0)                                                                         \
	X(INT, rename_high, 0)                                                                         \
	X(CHAR, rename_match_case, 0)                                                                  \
	X(CHAR, rename_regex, 0)                                                                       \
	X(INT, advanced_copy_to_x, 0)                                                                  \
	X(INT, advanced_copy_to_y, 0)                                                                  \
	X(INT, advanced_copy_to_wide, 0)                                                               \
	X(INT, advanced_copy_to_high, 0)                                                               \
	X(CHAR, advanced_copy_to_match_case, 0)                                                        \
	X(CHAR, advanced_copy_to_regex, 0)                                                             \
	X(INT, advanced_move_to_x, 0)                                                                  \
	X(INT, advanced_move_to_y, 0)                                                                  \
	X(INT, advanced_move_to_wide, 0)                                                               \
	X(INT, advanced_move_to_high, 0)                                                               \
	X(CHAR, advanced_move_to_match_case, 0)                                                        \
	X(CHAR, advanced_move_to_regex, 0)                                                             \
	X(INT, advanced_search_x, 0)                                                                   \
	X(INT, advanced_search_y, 0)                                                                   \
	X(INT, advanced_search_wide, 0)                                                                \
	X(INT, advanced_search_high, 0)                                                                \
	X(INT, advanced_search_page_y_offset, 0)                                                       \
	X(INT, advanced_search_focus_id, 0)                                                            \
	X(CHAR, advanced_search_warnings, 1)                                                           \
	X(INT, max_recv_size, 8388608)                                                                 \
	X(CHAR, display_full_path_name, 0)                                                             \
	X(INT, size_tiny, 10240)                                                                       \
	X(INT, size_small, 102400)                                                                     \
	X(INT, size_medium, 1048576)                                                                   \
	X(INT, size_large, 16777216)                                                                   \
	X(INT, size_huge, 134217728)                                                                   \
	X(CHAR, themed_toolbar, 1)                                                                     \
	X(CHAR, show_copy_name, 2)                                                                     \
	X(CHAR, show_copy_path, 2)                                                                     \
	X(CHAR, show_copy_full_name, 2)                                                                \
	X(CHAR, show_open_path, 2)                                                                     \
	X(CHAR, show_explore, 2)                                                                       \
	X(CHAR, show_explore_path, 2)                                                                  \
	X(CHAR, copy_path_folder_append_backslash, 0)                                                  \
	X(STRING, custom_verb01, L"")                                                                  \
	X(STRING, custom_verb02, L"")                                                                  \
	X(STRING, custom_verb03, L"")                                                                  \
	X(STRING, custom_verb04, L"")                                                                  \
	X(STRING, custom_verb05, L"")                                                                  \
	X(STRING, custom_verb06, L"")                                                                  \
	X(STRING, custom_verb07, L"")                                                                  \
	X(STRING, custom_verb08, L"")                                                                  \
	X(STRING, custom_verb09, L"")                                                                  \
	X(STRING, custom_verb10, L"")                                                                  \
	X(STRING, custom_verb11, L"")                                                                  \
	X(STRING, custom_verb12, L"")                                                                  \
	X(CHAR, filters_visible, 0)                                                                    \
	X(INT, filters_wide, 128)                                                                      \
	X(CHAR, filters_right_align, 1)                                                                \
	X(CHAR, filters_tab_stop, 0)                                                                   \
	X(STRING, filter, L"")                                                                         \
	X(STRING, filter_everything_name, L"")                                                         \
	X(INT, filter_organize_x, 0)                                                                   \
	X(INT, filter_organize_y, 0)                                                                   \
	X(INT, filter_organize_wide, 0)                                                                \
	X(INT, filter_organize_high, 0)                                                                \
	X(CHAR, preview_visible, 0)                                                                    \
	X(INT, preview_x, 640)                                                                         \
	X(CHAR, preview_tab_stop, 0)                                                                   \
	X(INT, preview_mag_filter, 0)                                                                  \
	X(INT, preview_min_filter, 0)                                                                  \
	X(CHAR, preview_fill, 0)                                                                       \
	X(CHAR, show_preview_handlers_in_preview_pane, 0)                                              \
	X(INT, preview_load_size, 0)                                                                   \
	X(HEX, preview_context, 0)                                                                     \
	X(CHAR, preview_release_handler_on_clear, 0)                                                   \
	X(STRING, sort, L"")                                                                           \
	X(CHAR, sort_ascending, 1)                                                                     \
	X(CHAR, always_keep_sort, 0)                                                                   \
	X(CHAR, index, 0)                                                                              \
	X(STRING, index_file_list, L"")                                                                \
	X(STRING, index_etp_server, L"")                                                               \
	X(CHAR, index_link_type, 1)                                                                    \
	X(CHAR, status_bar_visible, 1)                                                                 \
	X(CHAR, select_search_on_focus_mode, 1)                                                        \
	X(CHAR, select_search_on_set_mode, 2)                                                          \
	X(CHAR, search_history_enabled, 0)                                                             \
	X(CHAR, run_history_enabled, 1)                                                                \
	X(INT, search_history_days_to_keep, 90)                                                        \
	X(INT, run_history_days_to_keep, 90)                                                           \
	X(CHAR, search_history_keep_forever, 1)                                                        \
	X(CHAR, run_history_keep_forever, 1)                                                           \
	X(CHAR, search_history_always_suggest, 0)                                                      \
	X(CHAR, search_history_always_suggest_extend_toolbar, 0)                                       \
	X(INT, search_history_visible_count_max, 12)                                                   \
	X(INT, search_history_always_suggest_visible_count_max, 1)                                     \
	X(INT, search_history_show_all_max, 256)                                                       \
	X(INT, search_history_suggestion_max, 256)                                                     \
	X(INT, search_history_show_all_sort, 2)                                                        \
	X(INT, search_history_suggestion_sort, 1)                                                      \
	X(CHAR, search_history_show_above, 0)                                                          \
	X(CHAR, search_history_sort, 2)                                                                \
	X(CHAR, search_history_sort_ascending, 0)                                                      \
	X(INT, search_history_x, 0)                                                                    \
	X(INT, search_history_y, 0)                                                                    \
	X(INT, search_history_wide, 0)                                                                 \
	X(INT, search_history_high, 0)                                                                 \
	X(INT, search_history_column_search_wide, 208)                                                 \
	X(INT, search_history_column_search_order, 0)                                                  \
	X(INT, search_history_column_count_wide, 128)                                                  \
	X(INT, search_history_column_count_order, 1)                                                   \
	X(INT, search_history_column_date_wide, 128)                                                   \
	X(INT, search_history_column_date_order, 2)                                                    \
	X(CHAR, etp_server_enabled, 0)                                                                 \
	X(STRING, etp_server_bindings, L"")                                                            \
	X(INT, etp_server_port, 21)                                                                    \
	X(STRING, etp_server_username, L"")                                                            \
	X(STRING, etp_server_password, L"")                                                            \
	X(STRING, etp_server_welcome_message, L"")                                                     \
	X(STRING, etp_server_log_file_name, L"")                                                       \
	X(CHAR, etp_server_logging_enabled, 0)                                                         \
	X(INT, etp_server_log_max_size, 4194304)                                                       \
	X(INT, etp_server_log_delta_size, 524288)                                                      \
	X(CHAR, etp_server_allow_file_download, 1)                                                     \
	X(CHAR, ftp_allow_port, 1)                                                                     \
	X(CHAR, ftp_check_data_connection_ip, 1)                                                       \
	X(CHAR, http_server_enabled, 0)                                                                \
	X(STRING, http_server_bindings, L"")                                                           \
	X(STRING, http_title_format, L"")                                                              \
	X(INT, http_server_port, 80)                                                                   \
	X(STRING, http_server_username, L"")                                                           \
	X(STRING, http_server_password, L"")                                                           \
	X(STRING, http_server_home, L"")                                                               \
	X(STRING, http_server_default_page, L"")                                                       \
	X(STRING, http_server_log_file_name, L"")                                                      \
	X(CHAR, http_server_logging_enabled, 0)                                                        \
	X(INT, http_server_log_max_size, 4194304)                                                      \
	X(INT, http_server_log_delta_size, 524288)                                                     \
	X(CHAR, http_server_allow_file_download, 1)                                                    \
	X(INT, http_server_items_per_page, 32)                                                         \
	X(CHAR, http_server_show_drive_labels, 0)                                                      \
	X(STRING, http_server_strings, L"")                                                            \
	X(STRING, http_server_header, L"")                                                             \
	X(STRING, service_pipe_name, L"")

#define EV_CONFIG_EXTRA_KEYS(X)                                                                    \
                                                                                                   \
                                                                                                   \
	X(CHAR, run_as_admin, 0)                                                                       \
	X(CHAR, allow_http_server, 0)                                                                  \
	X(CHAR, allow_etp_server, 0)                                                                   \
	X(INT, name_column_pos, 0)                                                                     \
	X(INT, name_column_width, 320)                                                                 \
	X(INT, path_column_visible, 1)                                                                 \
	X(INT, path_column_pos, 1)                                                                     \
	X(INT, path_column_width, 320)                                                                 \
	X(INT, size_column_visible, 1)                                                                 \
	X(INT, size_column_pos, 2)                                                                     \
	X(INT, size_column_width, 120)                                                                 \
	X(INT, extension_column_visible, 0)                                                            \
	X(INT, extension_column_pos, 3)                                                                \
	X(INT, extension_column_width, 120)                                                            \
	X(INT, type_column_visible, 0)                                                                 \
	X(INT, type_column_pos, 4)                                                                     \
	X(INT, type_column_width, 120)                                                                 \
	X(INT, last_write_time_column_visible, 1)                                                      \
	X(INT, last_write_time_column_pos, 3)                                                          \
	X(INT, last_write_time_column_width, 191)                                                      \
	X(INT, creation_time_column_visible, 0)                                                        \
	X(INT, creation_time_column_pos, 6)                                                            \
	X(INT, creation_time_column_width, 191)                                                        \
	X(INT, date_accessed_column_visible, 0)                                                        \
	X(INT, date_accessed_column_pos, 7)                                                            \
	X(INT, date_accessed_column_width, 191)                                                        \
	X(INT, attribute_column_visible, 0)                                                            \
	X(INT, attribute_column_pos, 8)                                                                \
	X(INT, attribute_column_width, 87)                                                             \
	X(INT, date_recently_changed_column_visible, 0)                                                \
	X(INT, date_recently_changed_column_pos, 9)                                                    \
	X(INT, date_recently_changed_column_width, 191)                                                \
	X(INT, run_count_column_visible, 0)                                                            \
	X(INT, run_count_column_pos, 10)                                                               \
	X(INT, run_count_column_width, 120)                                                            \
	X(INT, date_run_column_visible, 0)                                                             \
	X(INT, date_run_column_pos, 11)                                                                \
	X(INT, date_run_column_width, 191)                                                             \
	X(INT, file_list_filename_column_visible, 0)                                                   \
	X(INT, file_list_filename_column_pos, 12)                                                      \
	X(INT, file_list_filename_column_width, 120)                                                   \
	X(STRING, translucent_selection_rectangle_background_color, L"")                               \
	X(STRING, translucent_selection_rectangle_border_color, L"")                                   \
	X(STRING, thumbnail_mouseover_border_color, L"")                                               \
	X(STRING, preview_background_color, L"")                                                       \
	X(STRING, ntfs_volume_guids, L"")                                                              \
	X(STRING, ntfs_volume_paths, L"")                                                              \
	X(STRING, ntfs_volume_roots, L"")                                                              \
	X(INT, ntfs_volume_includes, 1)                                                                \
	X(INT, ntfs_volume_load_recent_changes, 0)                                                     \
	X(STRING, ntfs_volume_include_onlys, L"")                                                      \
	X(INT, ntfs_volume_monitors, 1)                                                                \
	X(STRING, refs_volume_guids, L"")                                                              \
	X(STRING, refs_volume_paths, L"")                                                              \
	X(STRING, refs_volume_roots, L"")                                                              \
	X(STRING, refs_volume_includes, L"")                                                           \
	X(STRING, refs_volume_load_recent_changes, L"")                                                \
	X(STRING, refs_volume_include_onlys, L"")                                                      \
	X(STRING, refs_volume_monitors, L"")                                                           \
	X(STRING, filelists, L"")                                                                      \
	X(STRING, filelist_monitor_changes, L"")                                                       \
	X(STRING, folders, L"")                                                                        \
	X(STRING, folder_monitor_changes, L"")                                                         \
	X(STRING, folder_buffer_size_list, L"")                                                        \
	X(STRING, folder_rescan_if_full_list, L"")                                                     \
	X(STRING, folder_update_types, L"")                                                            \
	X(STRING, folder_update_days, L"")                                                             \
	X(STRING, folder_update_ats, L"")                                                              \
	X(STRING, folder_update_intervals, L"")                                                        \
	X(STRING, folder_update_interval_types, L"")                                                   \
	X(STRING, exclude_folders, L"")                                                                \
	X(STRING, connect_history_hosts, L"")                                                          \
	X(STRING, connect_history_ports, L"")                                                          \
	X(STRING, connect_history_usernames, L"")                                                      \
	X(STRING, connect_history_link_types, L"")                                                     \
	X(STRING, etp_client_rewrite_patterns, L"")                                                    \
	X(STRING, etp_client_rewrite_substitutions, L"")                                               \
	X(STRING, file_new_search_window_keys, L"")                                                    \
	X(STRING, file_open_file_list_keys, L"")                                                       \
	X(STRING, file_close_file_list_keys, L"")                                                      \
	X(STRING, file_close_keys, L"")                                                                \
	X(STRING, file_export_keys, L"")                                                               \
	X(STRING, file_copy_full_name_to_clipboard_keys, L"")                                          \
	X(STRING, file_copy_path_to_clipboard_keys, L"")                                               \
	X(STRING, file_set_run_count_keys, L"")                                                        \
	X(STRING, file_create_shortcut_keys, L"")                                                      \
	X(STRING, file_delete_keys, L"")                                                               \
	X(STRING, file_delete_permanently_keys, L"")                                                   \
	X(STRING, file_edit_keys, L"")                                                                 \
	X(STRING, file_open_keys, L"")                                                                 \
	X(STRING, file_open_selection_and_close_everything_keys, L"")                                  \
	X(STRING, file_explore_path_keys, L"")                                                         \
	X(STRING, file_open_new_keys, L"")                                                             \
	X(STRING, file_open_path_keys, L"")                                                            \
	X(STRING, file_open_with_keys, L"")                                                            \
	X(STRING, file_open_with_default_verb_keys, L"")                                               \
	X(STRING, file_play_keys, L"")                                                                 \
	X(STRING, file_preview_keys, L"")                                                              \
	X(STRING, file_print_keys, L"")                                                                \
	X(STRING, file_print_to_keys, L"")                                                             \
	X(STRING, file_properties_keys, L"")                                                           \
	X(STRING, file_read_extended_information_keys, L"")                                            \
	X(STRING, file_rename_keys, L"")                                                               \
	X(STRING, file_run_as_keys, L"")                                                               \
	X(STRING, file_exit_keys, L"")                                                                 \
	X(STRING, file_copy_name_to_clipboard_keys, L"")                                               \
	X(STRING, file_open_selection_and_do_not_close_everything_keys, L"")                           \
	X(STRING, file_open_most_run_keys, L"")                                                        \
	X(STRING, file_open_last_run_keys, L"")                                                        \
	X(STRING, file_custom_verb_1_keys, L"")                                                        \
	X(STRING, file_custom_verb_2_keys, L"")                                                        \
	X(STRING, file_custom_verb_3_keys, L"")                                                        \
	X(STRING, file_custom_verb_4_keys, L"")                                                        \
	X(STRING, file_custom_verb_5_keys, L"")                                                        \
	X(STRING, file_custom_verb_6_keys, L"")                                                        \
	X(STRING, file_custom_verb_7_keys, L"")                                                        \
	X(STRING, file_custom_verb_8_keys, L"")                                                        \
	X(STRING, file_custom_verb_9_keys, L"")                                                        \
	X(STRING, file_custom_verb_10_keys, L"")                                                       \
	X(STRING, file_custom_verb_11_keys, L"")                                                       \
	X(STRING, file_custom_verb_12_keys, L"")                                                       \
	X(STRING, indexes_folders_rescan_all_now_keys, L"")                                            \
	X(STRING, indexes_force_rebuild_keys, L"")                                                     \
	X(STRING, edit_cut_keys, L"")                                                                  \
	X(STRING, edit_copy_keys, L"")                                                                 \
	X(STRING, edit_paste_keys, L"")                                                                \
	X(STRING, edit_select_all_keys, L"")                                                           \
	X(STRING, edit_invert_selection_keys, L"")                                                     \
	X(STRING, edit_copy_to_folder_keys, L"")                                                       \
	X(STRING, edit_move_to_folder_keys, L"")                                                       \
	X(STRING, edit_advanced_advanced_copy_to_folder_keys, L"")                                     \
	X(STRING, edit_advanced_advanced_move_to_folder_keys, L"")                                     \
	X(STRING, view_filters_keys, L"")                                                              \
	X(STRING, view_preview_keys, L"")                                                              \
	X(STRING, view_status_bar_keys, L"")                                                           \
	X(STRING, view_details_keys, L"")                                                              \
	X(STRING, view_medium_thumbnails_keys, L"")                                                    \
	X(STRING, view_large_thumbnails_keys, L"")                                                     \
	X(STRING, view_extra_large_thumbnails_keys, L"")                                               \
	X(STRING, view_increase_thumbnail_size_keys, L"")                                              \
	X(STRING, view_decrease_thumbnail_size_keys, L"")                                              \
	X(STRING, view_window_size_small_keys, L"")                                                    \
	X(STRING, view_window_size_medium_keys, L"")                                                   \
	X(STRING, view_window_size_large_keys, L"")                                                    \
	X(STRING, view_window_size_auto_fit_keys, L"")                                                 \
	X(STRING, view_zoom_zoom_in_keys, L"")                                                         \
	X(STRING, view_zoom_zoom_out_keys, L"")                                                        \
	X(STRING, view_zoom_reset_keys, L"")                                                           \
	X(STRING, view_go_to_back_keys, L"")                                                           \
	X(STRING, view_go_to_forward_keys, L"")                                                        \
	X(STRING, view_go_to_home_keys, L"")                                                           \
	X(STRING, view_go_to_show_all_history_keys, L"")                                               \
	X(STRING, view_sort_by_name_keys, L"")                                                         \
	X(STRING, view_sort_by_path_keys, L"")                                                         \
	X(STRING, view_sort_by_size_keys, L"")                                                         \
	X(STRING, view_sort_by_extension_keys, L"")                                                    \
	X(STRING, view_sort_by_type_keys, L"")                                                         \
	X(STRING, view_sort_by_date_modified_keys, L"")                                                \
	X(STRING, view_sort_by_date_created_keys, L"")                                                 \
	X(STRING, view_sort_by_attributes_keys, L"")                                                   \
	X(STRING, view_sort_by_file_list_filename_keys, L"")                                           \
	X(STRING, view_sort_by_run_count_keys, L"")                                                    \
	X(STRING, view_sort_by_date_run_keys, L"")                                                     \
	X(STRING, view_sort_by_date_recently_changed_keys, L"")                                        \
	X(STRING, view_sort_by_date_accessed_keys, L"")                                                \
	X(STRING, view_sort_by_ascending_keys, L"")                                                    \
	X(STRING, view_sort_by_descending_keys, L"")                                                   \
	X(STRING, view_refresh_keys, L"")                                                              \
	X(STRING, view_fullscreen_keys, L"")                                                           \
	X(STRING, view_toggle_ltrrtl_direction_keys, L"")                                              \
	X(STRING, view_on_top_never_keys, L"")                                                         \
	X(STRING, view_on_top_always_keys, L"")                                                        \
	X(STRING, view_on_top_while_searching_keys, L"")                                               \
	X(STRING, search_match_case_keys, L"")                                                         \
	X(STRING, search_match_whole_word_keys, L"")                                                   \
	X(STRING, search_match_path_keys, L"")                                                         \
	X(STRING, search_match_diacritics_keys, L"")                                                   \
	X(STRING, search_enable_regex_keys, L"")                                                       \
	X(STRING, search_advanced_search_keys, L"")                                                    \
	X(STRING, search_add_to_filters_keys, L"")                                                     \
	X(STRING, search_organize_filters_keys, L"")                                                   \
	X(STRING, bookmarks_add_to_bookmarks_keys, L"")                                                \
	X(STRING, bookmarks_organize_bookmarks_keys, L"")                                              \
	X(STRING, tools_options_keys, L"")                                                             \
	X(STRING, tools_console_keys, L"")                                                             \
	X(STRING, tools_file_list_editor_keys, L"")                                                    \
	X(STRING, tools_connect_to_etp_server_keys, L"")                                               \
	X(STRING, tools_disconnect_from_etp_server_keys, L"")                                          \
	X(STRING, help_everything_help_keys, L"")                                                      \
	X(STRING, help_search_syntax_keys, L"")                                                        \
	X(STRING, help_regex_syntax_keys, L"")                                                         \
	X(STRING, help_command_line_options_keys, L"")                                                 \
	X(STRING, help_everything_website_keys, L"")                                                   \
	X(STRING, help_check_for_updates_keys, L"")                                                    \
	X(STRING, help_about_everything_keys, L"")                                                     \
	X(STRING, help_donate_keys, L"")                                                               \
	X(STRING, search_edit_focus_search_edit_keys, L"")                                             \
	X(STRING, search_edit_delete_previous_word_keys, L"")                                          \
	X(STRING, search_edit_auto_complete_search_keys, L"")                                          \
	X(STRING, search_edit_show_search_history_keys, L"")                                           \
	X(STRING, search_edit_show_all_search_history_keys, L"")                                       \
	X(STRING, result_list_item_up_keys, L"")                                                       \
	X(STRING, result_list_item_down_keys, L"")                                                     \
	X(STRING, result_list_page_up_keys, L"")                                                       \
	X(STRING, result_list_page_down_keys, L"")                                                     \
	X(STRING, result_list_start_of_list_keys, L"")                                                 \
	X(STRING, result_list_end_of_list_keys, L"")                                                   \
	X(STRING, result_list_item_up_extend_keys, L"")                                                \
	X(STRING, result_list_item_down_extend_keys, L"")                                              \
	X(STRING, result_list_page_up_extend_keys, L"")                                                \
	X(STRING, result_list_page_down_extend_keys, L"")                                              \
	X(STRING, result_list_start_of_list_extend_keys, L"")                                          \
	X(STRING, result_list_end_of_list_extend_keys, L"")                                            \
	X(STRING, result_list_focus_up_keys, L"")                                                      \
	X(STRING, result_list_focus_down_keys, L"")                                                    \
	X(STRING, result_list_focus_page_up_keys, L"")                                                 \
	X(STRING, result_list_focus_page_down_keys, L"")                                               \
	X(STRING, result_list_focus_start_of_list_keys, L"")                                           \
	X(STRING, result_list_focus_end_of_list_keys, L"")                                             \
	X(STRING, result_list_focus_up_extend_keys, L"")                                               \
	X(STRING, result_list_focus_down_extend_keys, L"")                                             \
	X(STRING, result_list_focus_page_up_extend_keys, L"")                                          \
	X(STRING, result_list_focus_page_down_extend_keys, L"")                                        \
	X(STRING, result_list_focus_start_of_list_extend_keys, L"")                                    \
	X(STRING, result_list_focus_end_of_list_extend_keys, L"")                                      \
	X(STRING, result_list_focus_result_list_keys, L"")                                             \
	X(STRING, result_list_focus_highest_run_count_result_keys, L"")                                \
	X(STRING, result_list_focus_last_run_result_keys, L"")                                         \
	X(STRING, result_list_toggle_path_column_keys, L"")                                            \
	X(STRING, result_list_toggle_size_column_keys, L"")                                            \
	X(STRING, result_list_toggle_extension_column_keys, L"")                                       \
	X(STRING, result_list_toggle_type_column_keys, L"")                                            \
	X(STRING, result_list_toggle_date_modified_column_keys, L"")                                   \
	X(STRING, result_list_toggle_date_created_column_keys, L"")                                    \
	X(STRING, result_list_toggle_attributes_column_keys, L"")                                      \
	X(STRING, result_list_toggle_file_list_filename_column_keys, L"")                              \
	X(STRING, result_list_toggle_run_count_column_keys, L"")                                       \
	X(STRING, result_list_toggle_date_recently_changed_column_keys, L"")                           \
	X(STRING, result_list_toggle_date_accessed_column_keys, L"")                                   \
	X(STRING, result_list_toggle_date_run_column_keys, L"")                                        \
	X(STRING, result_list_size_all_columns_to_fit_keys, L"")                                       \
	X(STRING, result_list_size_result_list_to_fit_keys, L"")                                       \
	X(STRING, result_list_context_menu_keys, L"")                                                  \
	X(STRING, result_list_scroll_left_or_thumbnail_left_keys, L"")                                 \
	X(STRING, result_list_scroll_right_or_thumbnail_right_keys, L"")                               \
	X(STRING, result_list_scroll_page_left_or_thumbnail_focus_left_keys, L"")                      \
	X(STRING, result_list_scroll_page_right_or_thumbnail_focus_right_keys, L"")                    \
	X(STRING, result_list_left_extend_keys, L"")                                                   \
	X(STRING, result_list_right_extend_keys, L"")                                                  \
	X(STRING, result_list_focus_left_extend_keys, L"")                                             \
	X(STRING, result_list_focus_right_extend_keys, L"")                                            \
	X(STRING, result_list_select_focus_keys, L"")                                                  \
	X(STRING, result_list_toggle_focus_selection_keys, L"")                                        \
	X(STRING, result_list_copy_as_csv_keys, L"")                                                   \
	X(STRING, preview_focus_preview_keys, L"")                                                     \
	X(STRING, result_list_font, L"")                                                               \
	X(STRING, result_list_font_size, L"")                                                          \
	X(STRING, search_edit_font, L"")                                                               \
	X(STRING, search_edit_font_size, L"")                                                          \
	X(STRING, status_bar_font, L"")                                                                \
	X(STRING, status_bar_font_size, L"")                                                           \
	X(STRING, header_font, L"")                                                                    \
	X(STRING, header_font_size, L"")                                                               \
	X(STRING, normal_background_color, L"")                                                        \
	X(STRING, normal_foreground_color, L"")                                                        \
	X(STRING, normal_bold, L"")                                                                    \
	X(STRING, highlighted_background_color, L"")                                                   \
	X(STRING, highlighted_foreground_color, L"")                                                   \
	X(STRING, highlighted_bold, L"")                                                               \
	X(STRING, current_sort_background_color, L"")                                                  \
	X(STRING, current_sort_foreground_color, L"")                                                  \
	X(STRING, current_sort_bold, L"")                                                              \
	X(STRING, current_sort_highlighted_background_color, L"")                                      \
	X(STRING, current_sort_highlighted_foreground_color, L"")                                      \
	X(STRING, current_sort_highlighted_bold, L"")                                                  \
	X(STRING, selected_background_color, L"")                                                      \
	X(STRING, selected_foreground_color, L"")                                                      \
	X(STRING, selected_bold, L"")                                                                  \
	X(STRING, selected_highlighted_background_color, L"")                                          \
	X(STRING, selected_highlighted_foreground_color, L"")                                          \
	X(STRING, selected_highlighted_bold, L"")                                                      \
	X(STRING, selected_inactive_background_color, L"")                                             \
	X(STRING, selected_inactive_foreground_color, L"")                                             \
	X(STRING, selected_inactive_bold, L"")                                                         \
	X(STRING, selected_inactive_highlighted_background_color, L"")                                 \
	X(STRING, selected_inactive_highlighted_foreground_color, L"")                                 \
	X(STRING, selected_inactive_highlighted_bold, L"")                                             \
	X(STRING, drop_target_background_color, L"")                                                   \
	X(STRING, drop_target_foreground_color, L"")                                                   \
	X(STRING, drop_target_bold, L"")                                                               \
	X(STRING, drop_target_highlighted_background_color, L"")                                       \
	X(STRING, drop_target_highlighted_foreground_color, L"")                                       \
	X(STRING, drop_target_highlighted_bold, L"")                                                   \
	X(STRING, mouseover_background_color, L"")                                                     \
	X(STRING, mouseover_foreground_color, L"")                                                     \
	X(STRING, mouseover_bold, L"")                                                                 \
	X(STRING, mouseover_highlighted_background_color, L"")                                         \
	X(STRING, mouseover_highlighted_foreground_color, L"")                                         \
	X(STRING, mouseover_highlighted_bold, L"")                                                     \
	X(STRING, mouseover_current_sort_background_color, L"")                                        \
	X(STRING, mouseover_current_sort_foreground_color, L"")                                        \
	X(STRING, mouseover_current_sort_bold, L"")                                                    \
	X(STRING, mouseover_current_sort_highlighted_background_color, L"")                            \
	X(STRING, mouseover_current_sort_highlighted_foreground_color, L"")                            \
	X(STRING, mouseover_current_sort_highlighted_bold, L"")                                        \
	X(STRING, alternate_row_background_color, L"")                                                 \
	X(STRING, alternate_row_foreground_color, L"")                                                 \
	X(STRING, alternate_row_bold, L"")                                                             \
	X(STRING, alternate_row_highlighted_background_color, L"")                                     \
	X(STRING, alternate_row_highlighted_foreground_color, L"")                                     \
	X(STRING, alternate_row_highlighted_bold, L"")                                                 \
	X(STRING, current_sort_alternate_row_background_color, L"")                                    \
	X(STRING, current_sort_alternate_row_foreground_color, L"")                                    \
	X(STRING, current_sort_alternate_row_bold, L"")                                                \
	X(STRING, current_sort_alternate_row_highlighted_background_color, L"")                        \
	X(STRING, current_sort_alternate_row_highlighted_foreground_color, L"")                        \
	X(STRING, current_sort_alternate_row_highlighted_bold, L"")                                    \
	X(STRING, hot_background_color, L"")                                                           \
	X(STRING, hot_foreground_color, L"")                                                           \
	X(STRING, hot_bold, L"")                                                                       \
	X(STRING, hot_highlighted_background_color, L"")                                               \
	X(STRING, hot_highlighted_foreground_color, L"")                                               \
	X(STRING, hot_highlighted_bold, L"")                                                           \
	X(STRING, selected_hot_background_color, L"")                                                  \
	X(STRING, selected_hot_foreground_color, L"")                                                  \
	X(STRING, selected_hot_bold, L"")                                                              \
	X(STRING, selected_hot_highlighted_background_color, L"")                                      \
	X(STRING, selected_hot_highlighted_foreground_color, L"")                                      \
	X(STRING, selected_hot_highlighted_bold, L"")                                                  \
	X(STRING, selected_inactive_hot_background_color, L"")                                         \
	X(STRING, selected_inactive_hot_foreground_color, L"")                                         \
	X(STRING, selected_inactive_hot_bold, L"")                                                     \
	X(STRING, selected_inactive_hot_highlighted_background_color, L"")                             \
	X(STRING, selected_inactive_hot_highlighted_foreground_color, L"")                             \
	X(STRING, selected_inactive_hot_highlighted_bold, L"")                                         \
	X(STRING, thumbnail_mouseover_background_color, L"")                                           \
	X(STRING, thumbnail_mouseover_foreground_color, L"")                                           \
	X(STRING, thumbnail_mouseover_bold, L"")                                                       \
	X(STRING, thumbnail_mouseover_highlighted_background_color, L"")                               \
	X(STRING, thumbnail_mouseover_highlighted_foreground_color, L"")                               \
	X(STRING, thumbnail_mouseover_highlighted_bold, L"")

#define EV_CFG_T_BOOL bool
#define EV_CFG_T_INT int
#define EV_CFG_T_UINT uint32_t
#define EV_CFG_T_CHAR int8_t
#define EV_CFG_T_HEX uint32_t
#define EV_CFG_T_STRING wstring
#define EV_CFG_T(kind) EV_CFG_T_##kind

#define EV_CFG_GET_BOOL GetBool
#define EV_CFG_GET_INT GetInt
#define EV_CFG_GET_UINT GetUInt
#define EV_CFG_GET_CHAR GetChar
#define EV_CFG_GET_HEX GetHex
#define EV_CFG_GET_STRING GetString
#define EV_CFG_GET(kind) EV_CFG_GET_##kind

#define EV_CFG_TAG_BOOL ::ev::core::BoolTag
#define EV_CFG_TAG_INT ::ev::core::IntTag
#define EV_CFG_TAG_UINT ::ev::core::UIntTag
#define EV_CFG_TAG_CHAR ::ev::core::CharTag
#define EV_CFG_TAG_HEX ::ev::core::HexTag
#define EV_CFG_TAG_STRING ::ev::core::StringTag

struct BoolTag {};
struct IntTag {};
struct UIntTag {};
struct CharTag {};
struct HexTag {};
struct StringTag {};

struct Config {
#define EV_CFG_DECL(kind, name, def) EV_CFG_T(kind) name = def;
	EV_CONFIG_KEYS(EV_CFG_DECL)
	EV_CONFIG_EXTRA_KEYS(EV_CFG_DECL)
#undef EV_CFG_DECL

	int8_t app_data = 0;
	int8_t allow_index_change = 0;
	wstring file_list_filename;

	void Load(const IniFile& ini, const wchar_t* section = kConfigSection);

	void Save(IniFile& ini, bool only_changed = true,
			  const wchar_t* section = kConfigSection) const;
};

constexpr size_t kConfigTableKeyCount = 0
#define EV_CFG_COUNT_TABLE(kind, name, def) +1
	EV_CONFIG_KEYS(EV_CFG_COUNT_TABLE)
#undef EV_CFG_COUNT_TABLE
	;
constexpr size_t kConfigExtraKeyCount = 0
#define EV_CFG_COUNT_EXTRA(kind, name, def) +1
	EV_CONFIG_EXTRA_KEYS(EV_CFG_COUNT_EXTRA)
#undef EV_CFG_COUNT_EXTRA
	;
constexpr size_t kConfigKeyCount = kConfigTableKeyCount + kConfigExtraKeyCount;

bool EnumeratePolicyEntries(vector<std::pair<wstring, wstring>>* out);

void SetPolicyEntriesForTest(const vector<std::pair<wstring, wstring>>* entries);

struct ConfigLocation {
	wstring ini_path;
	wstring data_dir;
	wstring db_path;
	bool from_registry = false;
	bool is_portable = false;
	bool read_only = false;
	bool no_db = false;
};

ConfigLocation ResolveConfigLocation(const wstring& config_override, const wstring& instance_name,
									 bool no_db, bool read_only);

bool ReadRegistryString(HKEY root, const wchar_t* subkey, const wchar_t* value, wstring* out);
bool ReadRegistryDword(HKEY root, const wchar_t* subkey, const wchar_t* value, DWORD* dwOut);
bool WriteRegistryString(HKEY root, const wchar_t* subkey, const wchar_t* value, wstring_view data);
bool WriteRegistryDword(HKEY root, const wchar_t* subkey, const wchar_t* value, DWORD dwData);

wstring BuildDatabasePath(const wstring& data_dir, bool multi_user, const wstring& machine_name,
						  const wstring& user_name, const wstring& instance_name = L"");

int SelfTest();

const wstring& SelfTestDetail();

wstring EvLogDefaultFileName(bool bService);
int EvLogLevelValue(int nLevelIndex);
int EvLogLevelColorAttribute(int nLevelIndex);
bool EvLogOpenDefaultDebugLog(bool bService);
void EvLogClose();
void EvLogPrintStartupHeader(int app_data, int service);

bool EvLanguageProbe(const wstring& data_dir, int language_setting);

}

#endif CONFIG_H98BA56D25D28991FE5FB1F3FE240D0E1
